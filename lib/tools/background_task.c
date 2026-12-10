#define LOG_MODULE     LOG_MOD_TOOL
#define LOG_MODULE_STR "tool"
#include "../util/log.h"
#include "background_task.h"
#include "messaging_tool.h"
#include "tool_param_dsl.h"
#include "tool_result_builder.h"
#include "../agent/tool_batch_executor.h"
#include "../ipc/message_store.h"
#include "../util/common_utils.h"
#include "../util/process_spawn.h"
#include <cJSON.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TAIL_LINES 20
#define TAIL_BYTES 4096

typedef struct {
    char id[16];
    pid_t pid;
    char* command;
    char path[PATH_MAX];
    time_t started;
} BackgroundTask;

/* Tool calls run on the executor thread; the REPL loop polls on the main thread. */
static pthread_mutex_t g_lock;
static pthread_once_t g_lock_once = PTHREAD_ONCE_INIT;
static BackgroundTask g_tasks[BACKGROUND_TASK_MAX];
static size_t g_count = 0;
static unsigned g_next_id = 1;
static Services* g_services = NULL;

static void init_lock(void) { pthread_mutex_init(&g_lock, NULL); }

static void lock(void) {
    pthread_once(&g_lock_once, init_lock);
    pthread_mutex_lock(&g_lock);
}

static void unlock(void) { pthread_mutex_unlock(&g_lock); }

/* sh -c receives the working directory as $1 and the command as $2, so
 * neither is ever spliced into shell text. The embedded Python's variables
 * would break any Python the command runs. */
static const char SPAWN_SCRIPT[] =
    "unset PYTHONHOME PYTHONDONTWRITEBYTECODE; cd -- \"$1\" || exit 127; exec /bin/sh -c \"$2\"";

static void finish_result(tool_result_builder_t* builder, ToolResult* result) {
    ToolResult* tmp = tool_result_builder_finalize(builder);
    if (tmp != NULL) {
        *result = *tmp;
        free(tmp);
    }
}

static void send_json_result(tool_result_builder_t* builder, ToolResult* result, cJSON* obj) {
    char* json = obj ? cJSON_PrintUnformatted(obj) : NULL;
    if (json != NULL) {
        tool_result_builder_set_success_json(builder, json);
    } else {
        tool_result_builder_set_error(builder, "Out of memory");
    }
    free(json);
    cJSON_Delete(obj);
    finish_result(builder, result);
}

/* Replaces each byte that does not start a valid UTF-8 sequence with '?'. */
static void sanitize_utf8(char* s) {
    unsigned char* p = (unsigned char*)s;
    while (*p) {
        size_t len = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        size_t i = 1;
        while (len > 1 && i < len && (p[i] & 0xC0) == 0x80) i++;
        if (len == 0 || i < len) {
            *p++ = '?';
        } else {
            p += len;
        }
    }
}

/* The last TAIL_LINES lines of the file, at most TAIL_BYTES; caller frees. */
static char* read_tail(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return strdup("");
    struct stat st;
    off_t start = 0;
    if (fstat(fd, &st) == 0 && st.st_size > TAIL_BYTES) start = st.st_size - TAIL_BYTES;
    char* buf = malloc(TAIL_BYTES + 1);
    ssize_t n = buf ? pread(fd, buf, TAIL_BYTES, start) : -1;
    close(fd);
    if (n < 0) {
        free(buf);
        return strdup("");
    }
    buf[n] = '\0';
    while (n > 0 && buf[n - 1] == '\n') buf[--n] = '\0';
    char* from = buf;
    int lines = 0;
    for (ssize_t i = n - 1; i >= 0; i--) {
        if (buf[i] == '\n' && ++lines == TAIL_LINES) {
            from = buf + i + 1;
            break;
        }
    }
    if (start > 0 && from == buf) {
        char* nl = strchr(buf, '\n');
        if (nl != NULL) from = nl + 1;
    }
    char* tail = strdup(from);
    free(buf);
    if (tail != NULL) sanitize_utf8(tail);
    return tail;
}

static void forget_task(size_t i) {
    free(g_tasks[i].command);
    g_tasks[i] = g_tasks[--g_count];
    memset(&g_tasks[g_count], 0, sizeof(g_tasks[g_count]));
}

static void add_exit_fields(cJSON* obj, int status) {
    if (WIFSIGNALED(status)) {
        cJSON_AddStringToObject(obj, "status", "killed");
        cJSON_AddNumberToObject(obj, "signal", WTERMSIG(status));
    } else {
        cJSON_AddStringToObject(obj, "status", "exited");
        cJSON_AddNumberToObject(obj, "exit_code", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    }
}

static void notify_completion(const BackgroundTask* task, int status) {
    message_store_t* store = services_get_message_store(g_services);
    char* parent_id = messaging_tool_get_agent_id();
    if (store == NULL || parent_id == NULL || parent_id[0] == '\0') {
        LOG_WARN("background task %s finished with no parent to notify", task->id);
        free(parent_id);
        return;
    }
    cJSON* msg = cJSON_CreateObject();
    char* tail = read_tail(task->path);
    char* sanitized_command = task->command ? strdup(task->command) : NULL;
    if (sanitized_command) sanitize_utf8(sanitized_command);
    cJSON_AddStringToObject(msg, "type", "task_completion");
    cJSON_AddStringToObject(msg, "task_id", task->id);
    cJSON_AddStringToObject(msg, "command", sanitized_command ? sanitized_command : "");
    add_exit_fields(msg, status);
    cJSON_AddNumberToObject(msg, "elapsed_seconds", (double)(time(NULL) - task->started));
    cJSON_AddStringToObject(msg, "output_path", task->path);
    cJSON_AddStringToObject(msg, "tail", tail ? tail : "");
    char* json = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    free(tail);
    free(sanitized_command);
    char msg_id[40];
    if (json == NULL || message_send_direct(store, task->id, parent_id, json, 0, msg_id) != 0) {
        LOG_ERROR("background task %s: failed to send completion message", task->id);
    }
    free(json);
    free(parent_id);
}

int background_tasks_poll(void) {
    int finished = 0;
    lock();
    for (size_t i = 0; i < g_count;) {
        int status = 0;
        pid_t r = waitpid(g_tasks[i].pid, &status, WNOHANG);
        if (r == g_tasks[i].pid) {
            notify_completion(&g_tasks[i], status);
            forget_task(i);
            finished++;
        } else {
            i++;
        }
    }
    unlock();
    return finished;
}

static void kill_and_reap(pid_t pid) {
    if (killpg(pid, SIGKILL) != 0) kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

void background_tasks_cleanup(void) {
    lock();
    while (g_count > 0) {
        kill_and_reap(g_tasks[g_count - 1].pid);
        forget_task(g_count - 1);
    }
    unlock();
}

int execute_shell_background_tool_call(const ToolCall* tool_call, ToolResult* result) {
    if (tool_call == NULL || result == NULL) return -1;
    tool_result_builder_t* builder = tool_result_builder_create(tool_call->id);
    if (builder == NULL) return -1;

    char* command = extract_string_param(tool_call->arguments, "command");
    char* working_dir = extract_string_param(tool_call->arguments, "working_dir");
    char dir[PATH_MAX];
    if (command == NULL || command[0] == '\0') {
        tool_result_builder_set_error(builder, "Missing required parameter: command");
    } else if (tool_result_spill_dir(dir, sizeof(dir)) != 0) {
        tool_result_builder_set_error(builder, "Cannot create the task output directory");
    } else {
        lock();
        if (g_count >= BACKGROUND_TASK_MAX) {
            unlock();
            tool_result_builder_set_error(builder, "Too many background tasks running (max %d); stop one with task_stop",
                                          BACKGROUND_TASK_MAX);
        } else {
            BackgroundTask* task = &g_tasks[g_count];
            char id[sizeof(task->id)];
            snprintf(id, sizeof(id), "task-%u", g_next_id++);
            memcpy(task->id, id, sizeof(id));
            int w = snprintf(task->path, sizeof(task->path), "%s/%s.log", dir, id);
            char* argv[] = {"/bin/sh", "-c", (char*)SPAWN_SCRIPT, "sh",
                            (working_dir && working_dir[0]) ? working_dir : ".", command, NULL};
            task->pid = (w > 0 && (size_t)w < sizeof(task->path)) ? process_spawn_logged(argv, task->path) : -1;
            if (task->pid < 0) {
                memset(task, 0, sizeof(*task));
                unlock();
                tool_result_builder_set_error(builder, "Failed to start the command");
            } else {
                task->command = command;
                command = NULL;
                task->started = time(NULL);
                g_count++;
                cJSON* obj = cJSON_CreateObject();
                cJSON_AddStringToObject(obj, "task_id", task->id);
                cJSON_AddStringToObject(obj, "output_path", task->path);
                cJSON_AddStringToObject(obj, "note",
                    "Running in the background. A task_completion message arrives when it exits; do not poll.");
                unlock();
                free(working_dir);
                send_json_result(builder, result, obj);
                return 0;
            }
        }
    }
    free(command);
    free(working_dir);
    finish_result(builder, result);
    return 0;
}

int execute_task_stop_tool_call(const ToolCall* tool_call, ToolResult* result) {
    if (tool_call == NULL || result == NULL) return -1;
    tool_result_builder_t* builder = tool_result_builder_create(tool_call->id);
    if (builder == NULL) return -1;

    char* id = extract_string_param(tool_call->arguments, "task_id");
    lock();
    size_t i = 0;
    while (id != NULL && i < g_count && strcmp(g_tasks[i].id, id) != 0) i++;
    if (id == NULL || i == g_count) {
        unlock();
        tool_result_builder_set_error(builder, "No running background task '%s'", id ? id : "");
        free(id);
        finish_result(builder, result);
        return 0;
    }
    kill_and_reap(g_tasks[i].pid);
    char* tail = read_tail(g_tasks[i].path);
    cJSON* obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "task_id", g_tasks[i].id);
    cJSON_AddStringToObject(obj, "status", "stopped");
    cJSON_AddStringToObject(obj, "output_path", g_tasks[i].path);
    cJSON_AddStringToObject(obj, "tail", tail ? tail : "");
    forget_task(i);
    unlock();
    free(tail);
    free(id);
    send_json_result(builder, result, obj);
    return 0;
}

static const ParamDef SHELL_BACKGROUND_PARAMS[] = {
    {.name = "command", .type = "string", .description = "Shell command to run (sh -c)", .required = 1},
    {.name = "working_dir", .type = "string", .description = "Directory to run it in (default: current directory)",
     .required = 0},
};

static const ParamDef TASK_STOP_PARAMS[] = {
    {.name = "task_id", .type = "string", .description = "ID returned by shell_background", .required = 1},
};

static const ToolDef BACKGROUND_TOOL_DEFS[] = {
    {
        .name = "shell_background",
        .description = "Run a shell command in the background and return immediately with a task_id and the path of "
                       "its output file. Use it for builds, test suites, servers and anything else slower than ~30 "
                       "seconds. When the command exits, a task_completion message arrives with its exit code and "
                       "last lines of output: keep working or end your turn, and never poll it with sleep. Read the "
                       "output file with read_file for more.",
        .params = SHELL_BACKGROUND_PARAMS,
        .param_count = 2,
        .execute = execute_shell_background_tool_call,
    },
    {
        .name = "task_stop",
        .description = "Kill a background task started with shell_background and its child processes.",
        .params = TASK_STOP_PARAMS,
        .param_count = 1,
        .execute = execute_task_stop_tool_call,
    },
};

int register_background_task_tools(ToolRegistry* registry, Services* services) {
    if (registry == NULL) return -1;
    g_services = services;
    int n = (int)(sizeof(BACKGROUND_TOOL_DEFS) / sizeof(BACKGROUND_TOOL_DEFS[0]));
    return register_tools_from_defs(registry, BACKGROUND_TOOL_DEFS, n) == n ? 0 : -1;
}
