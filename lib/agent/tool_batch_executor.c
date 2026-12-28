#define LOG_MODULE     LOG_MOD_TOOL
#define LOG_MODULE_STR "tool"
#include "../util/log.h"

#include "tool_batch_executor.h"
#include "../util/interrupt.h"
#include "../ui/output_formatter.h"
#include "../ui/json_output.h"
#include "../mcp/mcp_client.h"
#include "../ui/spinner.h"
#include "../plugin/hook_dispatcher.h"
#include "../plugin/plugin_manager.h"
#include "../util/config.h"
#include <defaults.h>
#include <cJSON.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int call_index;
    int slot;
    int approved;
    int thread_safe;
} PreScreenEntry;

typedef struct {
    ToolBatchContext* ctx;
    ToolCall* call;
    ToolResult* result;
    int cap;
    int json_mode;
} WorkerArg;

static void fill_error_result(ToolResult* result, const char* call_id,
                               const char* error_json) {
    free(result->tool_call_id);
    free(result->result);
    result->tool_call_id = call_id ? strdup(call_id) : NULL;
    result->result = strdup(error_json);
    result->success = 0;
}

static int is_utf8_continuation(char c) {
    return ((unsigned char)c & 0xC0) == 0x80;
}

/* Keyed by pid so a process only ever writes and deletes its own files. */
static int spill_dir_path(char* buf, size_t n) {
    const char* tmp = getenv("TMPDIR");
    if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
    int tmp_len = (int)strlen(tmp);
    while (tmp_len > 1 && tmp[tmp_len - 1] == '/') tmp_len--;
    int w = snprintf(buf, n, "%.*s/scaffold-tool-output/%d", tmp_len, tmp, (int)getpid());
    return (w > 0 && (size_t)w < n) ? 0 : -1;
}

static int ensure_private_dir(const char* path) {
    if (mkdir(path, 0700) == 0) return 0;
    if (errno != EEXIST) return -1;
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) return -1;
    return 0;
}

static int write_all(int fd, const char* s, size_t len) {
    while (len > 0) {
        ssize_t w = write(fd, s, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        s += w;
        len -= (size_t)w;
    }
    return 0;
}

int tool_result_spill_dir(char* buf, size_t n) {
    if (buf == NULL || spill_dir_path(buf, n) != 0) return -1;
    char* slash = strrchr(buf, '/');
    *slash = '\0';
    int root_ok = ensure_private_dir(buf);
    *slash = '/';
    return (root_ok != 0 || ensure_private_dir(buf) != 0) ? -1 : 0;
}

/* Returns the written file's path (caller frees), or NULL. */
static char* spill_full_output(const char* call_id, const char* text, size_t len) {
    char dir[PATH_MAX];
    if (tool_result_spill_dir(dir, sizeof(dir)) != 0) return NULL;

    char name[129];
    size_t n = 0;
    for (const char* c = call_id ? call_id : ""; *c != '\0' && n < sizeof(name) - 1; c++) {
        int safe = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                   (*c >= '0' && *c <= '9') || *c == '-' || *c == '_';
        name[n++] = safe ? *c : '_';
    }
    name[n] = '\0';

    char path[PATH_MAX];
    int w = snprintf(path, sizeof(path), "%s/%s.txt", dir, n > 0 ? name : "result");
    if (w <= 0 || (size_t)w >= sizeof(path)) return NULL;

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return NULL;
    int rc = write_all(fd, text, len);
    if (close(fd) != 0) rc = -1;
    if (rc != 0) {
        unlink(path);
        return NULL;
    }
    return strdup(path);
}

void tool_result_apply_cap(ToolResult* result, size_t max_bytes) {
    if (result == NULL || result->result == NULL || max_bytes == 0) return;

    const char* s = result->result;
    size_t len = strlen(s);
    if (len <= max_bytes) return;

    size_t head = max_bytes / 2;
    while (head > 0 && is_utf8_continuation(s[head])) head--;
    size_t tail_start = len - (max_bytes - max_bytes / 2);
    while (tail_start < len && is_utf8_continuation(s[tail_start])) tail_start++;

    const char* id = result->tool_call_id ? result->tool_call_id : "?";
    char* spill_path = spill_full_output(result->tool_call_id, s, len);
    if (spill_path == NULL) {
        LOG_WARN("Could not save full tool result for %s", id);
    }

    char marker[PATH_MAX + 96];
    int marker_len = spill_path
        ? snprintf(marker, sizeof(marker), "\n[... %zu bytes omitted; full output: %s ...]\n",
                   tail_start - head, spill_path)
        : snprintf(marker, sizeof(marker), "\n[... %zu bytes omitted ...]\n",
                   tail_start - head);
    free(spill_path);
    size_t tail_len = len - tail_start;
    char* capped = malloc(head + (size_t)marker_len + tail_len + 1);
    if (capped == NULL) return;

    memcpy(capped, s, head);
    memcpy(capped + head, marker, (size_t)marker_len);
    memcpy(capped + head + marker_len, s + tail_start, tail_len + 1);

    LOG_INFO("Capped tool result for %s: %zu -> %zu bytes", id, len,
             head + (size_t)marker_len + tail_len);
    free(result->result);
    result->result = capped;
}

static void remove_dir_files(const char* dir) {
    DIR* d = opendir(dir);
    if (d == NULL) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char path[PATH_MAX];
        int w = snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (w > 0 && (size_t)w < sizeof(path)) unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

void tool_result_spill_cleanup(void) {
    char dir[PATH_MAX];
    if (spill_dir_path(dir, sizeof(dir)) != 0) return;
    remove_dir_files(dir);
}

void tool_result_spill_sweep_stale(void) {
    char root[PATH_MAX];
    if (spill_dir_path(root, sizeof(root)) != 0) return;
    *strrchr(root, '/') = '\0';
    DIR* d = opendir(root);
    if (d == NULL) return;
    struct dirent* e;
    while ((e = readdir(d)) != NULL) {
        char* end = NULL;
        long pid = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end != '\0' || pid <= 0 || pid == (long)getpid()) continue;
        /* EPERM means the pid is alive under another user. */
        if (kill((pid_t)pid, 0) == 0 || errno != ESRCH) continue;
        char path[PATH_MAX];
        int w = snprintf(path, sizeof(path), "%s/%s", root, e->d_name);
        if (w <= 0 || (size_t)w >= sizeof(path)) continue;
        struct stat st;
        if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) continue;
        remove_dir_files(path);
    }
    closedir(d);
}

const char TOOL_BATCH_INTERRUPTED_RESULT[] =
    "{\"error\": \"interrupted\", \"message\": \"Cancelled by user\"}";

static void fill_remaining_interrupted(ToolBatchContext* ctx,
                                        ToolCall* calls, int call_count,
                                        int start, int compact,
                                        ToolResult* results, int* call_indices,
                                        int* count) {
    int json_mode = ctx->session->session_data.config.json_output_mode;
    for (int j = start; j < call_count; j++) {
        if (compact && tool_orchestration_is_duplicate(ctx->orchestration, calls[j].id)) {
            continue;
        }
        int s = compact ? *count : j;
        if (compact) call_indices[*count] = j;
        fill_error_result(&results[s], calls[j].id, TOOL_BATCH_INTERRUPTED_RESULT);
        if (json_mode) {
            json_output_tool_result(calls[j].id, results[s].result, 1);
        }
        (*count)++;
    }
}

static _Thread_local AgentSession* tl_dispatch_session = NULL;

AgentSession* tool_batch_current_session(void) {
    return tl_dispatch_session;
}

void tool_batch_dispatch(AgentSession* session, ToolCall* call, ToolResult* result) {
    AgentSession* outer = tl_dispatch_session;
    tl_dispatch_session = session;

    if (hook_dispatch_pre_tool_execute(&session->plugin_manager,
                                        session, call, result) == HOOK_STOP) {
        tl_dispatch_session = outer;
        return;
    }
    /* Ctrl+C cuts pre_tool_execute short, so the tool must not run unchecked. */
    if (interrupt_requested()) {
        fill_error_result(result, call->id, TOOL_BATCH_INTERRUPTED_RESULT);
        tl_dispatch_session = outer;
        return;
    }

    if (strncmp(call->name, "mcp_", 4) == 0) {
        if (mcp_client_execute_tool(&session->mcp_client, call, result) == 0) {
            LOG_INFO("Executed tool: %s (id=%s)", call->name, call->id);
        }
    } else if (strncmp(call->name, PLUGIN_TOOL_PREFIX, PLUGIN_TOOL_PREFIX_LEN) == 0) {
        if (plugin_manager_execute_tool(&session->plugin_manager, call, result) == 0) {
            LOG_INFO("Executed tool: %s (id=%s)", call->name, call->id);
        }
    } else if (execute_tool_call(&session->tools, call, result) != 0) {
        LOG_ERROR("Failed to execute tool call %s", call->name);
        fill_error_result(result, call->id, "Tool execution failed");
    } else {
        LOG_INFO("Executed tool: %s (id=%s)", call->name, call->id);
    }

    hook_dispatch_post_tool_execute(&session->plugin_manager,
                                    session, call, result);
    tl_dispatch_session = outer;
}

static void show_result(const ToolCall* call, const ToolResult* result) {
    display_streaming_tool_result(call->id, call->name, call->arguments,
                                  result->result, result->success);

    if (strcmp(call->name, "subagent") == 0 && result->success) {
        cJSON *args_json = cJSON_Parse(call->arguments);
        if (args_json) {
            cJSON *task_item = cJSON_GetObjectItem(args_json, "task");
            const char *task_str = (task_item && cJSON_IsString(task_item))
                                   ? task_item->valuestring : "subagent";
            display_agents_launched(1, &task_str);
            cJSON_Delete(args_json);
        }
    }
}

/* Shows the result as soon as this tool finishes, so a slow tool in the
 * batch does not hold back the results of the others. */
static void run_tool(WorkerArg* w) {
    spinner_start(w->call->id, w->call->name, w->call->arguments);
    tool_batch_dispatch(w->ctx->session, w->call, w->result);
    spinner_stop(w->call->id);

    if (w->cap > 0) {
        tool_result_apply_cap(w->result, (size_t)w->cap);
    }
    if (!w->json_mode) {
        show_result(w->call, w->result);
    }
}

static void* worker_thread(void* arg) {
    run_tool((WorkerArg*)arg);
    return NULL;
}

int tool_batch_execute(ToolBatchContext* ctx,
                       ToolCall* calls,
                       int call_count,
                       ToolResult* results,
                       int* call_indices,
                       int* executed_count) {
    if (ctx == NULL || ctx->session == NULL || calls == NULL || executed_count == NULL) {
        return -1;
    }

    int compact = (call_indices != NULL);
    int count = 0;
    int status = 0;
    int json_mode = ctx->session->session_data.config.json_output_mode;

    /* Phase 1: Pre-screen (serial) — dedup, subagent limits */
    PreScreenEntry* approved = calloc(call_count, sizeof(PreScreenEntry));
    WorkerArg* args = calloc(call_count, sizeof(WorkerArg));
    if (approved == NULL || args == NULL) {
        free(approved);
        free(args);
        *executed_count = 0;
        return -1;
    }
    int approved_count = 0;

    for (int i = 0; i < call_count; i++) {
        if (interrupt_pending()) {
            interrupt_acknowledge();
            status = -2;
            display_cancellation_message(i, call_count, json_mode);
            fill_remaining_interrupted(ctx, calls, call_count, i, compact,
                                       results, call_indices, &count);
            break;
        }

        if (compact) {
            if (tool_orchestration_is_duplicate(ctx->orchestration, calls[i].id)) {
                LOG_DEBUG("Skipping already executed tool: %s (id=%s)",
                          calls[i].name, calls[i].id);
                continue;
            }
            if (tool_orchestration_mark_executed(ctx->orchestration, calls[i].id) != 0) {
                LOG_WARN("Failed to track tool call ID %s, skipping execution",
                         calls[i].id);
                continue;
            }
            call_indices[count] = i;
        }

        int slot = compact ? count : i;

        if (!tool_orchestration_can_spawn_subagent(ctx->orchestration, calls[i].name)) {
            LOG_DEBUG("Skipping duplicate subagent call %d (id=%s)", i, calls[i].id);
            fill_error_result(&results[slot], calls[i].id,
                              "{\"error\": \"duplicate_subagent\", \"message\": "
                              "\"Only one subagent can be spawned per turn. "
                              "A subagent was already spawned in this batch.\"}");
            if (!json_mode) {
                display_streaming_tool_result(calls[i].id, calls[i].name,
                                              calls[i].arguments,
                                              "Duplicate subagent blocked", 0);
            } else {
                json_output_tool_result(calls[i].id, results[slot].result, 1);
            }
            count++;
            continue;
        } else if (strcmp(calls[i].name, "subagent") == 0) {
            LOG_DEBUG("First subagent call (id=%s)", calls[i].id);
        }

        PreScreenEntry* e = &approved[approved_count++];
        e->call_index = i;
        e->slot = slot;
        e->approved = 1;
        e->thread_safe = 0;
        for (size_t t = 0; t < ctx->session->tools.functions.count; t++) {
            if (strcmp(ctx->session->tools.functions.data[t].name, calls[i].name) == 0) {
                e->thread_safe = ctx->session->tools.functions.data[t].thread_safe;
                break;
            }
        }
        count++;
    }

    if (status != 0 || approved_count == 0) {
        free(approved);
        free(args);
        *executed_count = count;
        return status;
    }

    /* Phase 2: Execute (parallel for 2+ thread-safe tools, else serial) */
    int all_thread_safe = 1;
    for (int k = 0; k < approved_count; k++) {
        if (!approved[k].thread_safe) {
            all_thread_safe = 0;
            break;
        }
    }

    int use_parallel = (approved_count >= 2 && all_thread_safe);
    LOG_DEBUG("Batch: %d approved tools, all_thread_safe=%d, parallel=%d",
              approved_count, all_thread_safe, use_parallel);

    int cap = config_get_int("tool_result_max_bytes", DEFAULT_TOOL_RESULT_MAX_BYTES);
    for (int k = 0; k < approved_count; k++) {
        PreScreenEntry* e = &approved[k];
        args[k] = (WorkerArg){
            .ctx = ctx,
            .call = &calls[e->call_index],
            .result = &results[e->slot],
            .cap = cap,
            .json_mode = json_mode
        };
    }

    pthread_t* threads = use_parallel ? malloc(approved_count * sizeof(pthread_t)) : NULL;
    int* created = use_parallel ? calloc(approved_count, sizeof(int)) : NULL;
    if (use_parallel && threads != NULL && created != NULL) {
        for (int k = 0; k < approved_count; k++) {
            if (pthread_create(&threads[k], NULL, worker_thread, &args[k]) != 0) {
                LOG_WARN("Failed to create thread for tool %s, executing inline",
                         args[k].call->name);
                run_tool(&args[k]);
            } else {
                created[k] = 1;
            }
        }
        for (int k = 0; k < approved_count; k++) {
            if (created[k]) {
                pthread_join(threads[k], NULL);
            }
        }
    } else {
        for (int k = 0; k < approved_count; k++) {
            if (interrupt_pending()) {
                fill_error_result(args[k].result, args[k].call->id, TOOL_BATCH_INTERRUPTED_RESULT);
                if (!json_mode) show_result(args[k].call, args[k].result);
                continue;
            }
            run_tool(&args[k]);
        }
    }
    free(threads);
    free(created);
    free(args);

    if (interrupt_pending()) {
        interrupt_acknowledge();
        status = -2;
    }

    /* Phase 3: JSON events in original call order */
    if (json_mode) {
        for (int k = 0; k < approved_count; k++) {
            PreScreenEntry* e = &approved[k];
            json_output_tool_result(calls[e->call_index].id, results[e->slot].result,
                                    !results[e->slot].success);
        }
    }

    free(approved);

    *executed_count = count;
    return status;
}
