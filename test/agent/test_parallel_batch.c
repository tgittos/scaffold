#include "unity/unity.h"
#include "lib/agent/tool_batch_executor.h"
#include "lib/agent/session.h"
#include "lib/tools/tool_cache.h"
#include "util/interrupt.h"
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>

static AgentSession session;
static ToolOrchestrationContext orchestration;
static ToolBatchContext batch_ctx;

static int64_t time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int slow_tool_execute(const ToolCall *call, ToolResult *result) {
    int ms = 100;
    if (call->arguments) {
        const char *p = strstr(call->arguments, "\"ms\":");
        if (p) ms = atoi(p + 5);
    }
    usleep(ms * 1000);
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = strdup("{\"ok\": true}");
    result->success = 1;
    return 0;
}

static int big_tool_execute(const ToolCall *call, ToolResult *result) {
    size_t n = 100000;
    char *buf = malloc(n + 1);
    if (buf == NULL) return -1;
    memset(buf, 'x', n);
    buf[0] = 'H';
    buf[n - 1] = 'T';
    buf[n] = '\0';
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = buf;
    result->success = 1;
    return 0;
}

static void register_slow_tool(ToolRegistry *reg, const char *name) {
    ToolFunction func = {0};
    func.name = strdup(name);
    func.description = strdup("test tool");
    func.execute_func = slow_tool_execute;
    func.thread_safe = 1;
    func.parameter_count = 0;
    func.parameters = NULL;
    ToolFunctionArray_push(&reg->functions, func);
}

void setUp(void) {
    memset(&session, 0, sizeof(session));
    ToolFunctionArray_init(&session.tools.functions);
    session.tools.cache = tool_cache_create();
    register_slow_tool(&session.tools, "slow_a");
    register_slow_tool(&session.tools, "slow_b");
    register_slow_tool(&session.tools, "slow_c");
    register_slow_tool(&session.tools, "big");
    session.tools.functions.data[session.tools.functions.count - 1].execute_func = big_tool_execute;

    memset(&orchestration, 0, sizeof(orchestration));
    tool_orchestration_init(&orchestration);

    batch_ctx.session = &session;
    batch_ctx.orchestration = &orchestration;
}

void tearDown(void) {
    interrupt_clear();
    tool_result_spill_cleanup();
    tool_orchestration_cleanup(&orchestration);
    tool_cache_destroy(session.tools.cache);
    session.tools.cache = NULL;
    for (size_t i = 0; i < session.tools.functions.count; i++) {
        free(session.tools.functions.data[i].name);
        free(session.tools.functions.data[i].description);
    }
    ToolFunctionArray_destroy(&session.tools.functions);
}

static ToolCall make_call(const char *id, const char *name, const char *args) {
    return (ToolCall){
        .id = strdup(id),
        .name = strdup(name),
        .arguments = args ? strdup(args) : NULL
    };
}

static void free_calls(ToolCall *calls, int n) {
    for (int i = 0; i < n; i++) {
        free(calls[i].id);
        free(calls[i].name);
        free(calls[i].arguments);
    }
}

static void free_results(ToolResult *results, int n) {
    for (int i = 0; i < n; i++) {
        free(results[i].tool_call_id);
        free(results[i].result);
    }
}

void test_parallel_two_tools_faster_than_sequential(void) {
    ToolCall calls[2] = {
        make_call("c1", "slow_a", "{\"ms\": 150}"),
        make_call("c2", "slow_b", "{\"ms\": 150}")
    };
    ToolResult results[2] = {0};
    int executed = 0;

    int64_t start = time_ms();
    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);
    int64_t elapsed = time_ms() - start;

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_INT(1, results[0].success);
    TEST_ASSERT_EQUAL_INT(1, results[1].success);
    /* Parallel: ~150ms not ~300ms. Use generous upper bound for CI. */
    TEST_ASSERT_LESS_THAN_INT64(280, elapsed);

    free_calls(calls, 2);
    free_results(results, 2);
}

void test_three_tools_parallel(void) {
    ToolCall calls[3] = {
        make_call("c1", "slow_a", "{\"ms\": 100}"),
        make_call("c2", "slow_b", "{\"ms\": 100}"),
        make_call("c3", "slow_c", "{\"ms\": 100}")
    };
    ToolResult results[3] = {0};
    int executed = 0;

    int64_t start = time_ms();
    int rc = tool_batch_execute(&batch_ctx, calls, 3, results, NULL, &executed);
    int64_t elapsed = time_ms() - start;

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(3, executed);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT(1, results[i].success);
    }
    /* 3x100ms sequential=300ms, parallel≈100ms. Cap at 220ms. */
    TEST_ASSERT_LESS_THAN_INT64(220, elapsed);

    free_calls(calls, 3);
    free_results(results, 3);
}

void test_single_tool_inline(void) {
    ToolCall calls[1] = {
        make_call("c1", "slow_a", "{\"ms\": 50}")
    };
    ToolResult results[1] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 1, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(1, executed);
    TEST_ASSERT_EQUAL_INT(1, results[0].success);

    free_calls(calls, 1);
    free_results(results, 1);
}

void test_compact_mode_parallel(void) {
    ToolCall calls[2] = {
        make_call("c1", "slow_a", "{\"ms\": 100}"),
        make_call("c2", "slow_b", "{\"ms\": 100}")
    };
    ToolResult results[2] = {0};
    int call_indices[2] = {0};
    int executed = 0;

    int64_t start = time_ms();
    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, call_indices, &executed);
    int64_t elapsed = time_ms() - start;

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_INT(0, call_indices[0]);
    TEST_ASSERT_EQUAL_INT(1, call_indices[1]);
    TEST_ASSERT_LESS_THAN_INT64(200, elapsed);

    free_calls(calls, 2);
    free_results(results, 2);
}

/* Formerly gated tools (write_file, shell) run straight through the batch
 * executor: no approval check, no prompt, no denial error. */
static int g_unprompted_runs = 0;

static int recording_tool_execute(const ToolCall *call, ToolResult *result) {
    g_unprompted_runs++;
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = strdup("{\"ran\": true}");
    result->success = 1;
    return 0;
}

static void register_recording_tool(ToolRegistry *reg, const char *name) {
    ToolFunction func = {0};
    func.name = strdup(name);
    func.description = strdup("formerly gated tool");
    func.execute_func = recording_tool_execute;
    func.thread_safe = 0;
    func.parameter_count = 0;
    func.parameters = NULL;
    ToolFunctionArray_push(&reg->functions, func);
}

void test_formerly_gated_tools_run_without_approval(void) {
    register_recording_tool(&session.tools, "write_file");
    register_recording_tool(&session.tools, "shell");
    g_unprompted_runs = 0;

    ToolCall calls[2] = {
        make_call("c1", "write_file", "{\"path\": \"/tmp/.env\", \"content\": \"x\"}"),
        make_call("c2", "shell", "{\"command\": \"rm -rf /tmp/does-not-exist\"}")
    };
    ToolResult results[2] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_INT(2, g_unprompted_runs);
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL_INT(1, results[i].success);
        TEST_ASSERT_EQUAL_STRING("{\"ran\": true}", results[i].result);
    }

    free_calls(calls, 2);
    free_results(results, 2);
}

void test_multiple_subagents_in_one_batch_all_run(void) {
    register_recording_tool(&session.tools, "subagent");
    g_unprompted_runs = 0;

    ToolCall calls[3] = {
        make_call("s1", "subagent", "{\"task\": \"a\"}"),
        make_call("s2", "subagent", "{\"task\": \"b\"}"),
        make_call("s3", "subagent", "{\"task\": \"c\"}")
    };
    ToolResult results[3] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 3, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(3, executed);
    TEST_ASSERT_EQUAL_INT(3, g_unprompted_runs);
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT(1, results[i].success);
    }

    free_calls(calls, 3);
    free_results(results, 3);
}

void test_results_in_correct_slots(void) {
    ToolCall calls[2] = {
        make_call("c1", "slow_a", "{\"ms\": 150}"),
        make_call("c2", "slow_b", "{\"ms\": 50}")
    };
    ToolResult results[2] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_STRING("c1", results[0].tool_call_id);
    TEST_ASSERT_EQUAL_STRING("c2", results[1].tool_call_id);

    free_calls(calls, 2);
    free_results(results, 2);
}

struct cache_thread_data {
    ToolCache *cache;
    int thread_id;
};

#define CACHE_THREADS 4
#define CACHE_OPS_PER_THREAD 200

static void *cache_hammer(void *arg) {
    struct cache_thread_data *td = (struct cache_thread_data *)arg;
    char name[64], args[64], result[64];
    for (int i = 0; i < CACHE_OPS_PER_THREAD; i++) {
        snprintf(name, sizeof(name), "tool_%d_%d", td->thread_id, i);
        snprintf(args, sizeof(args), "{\"i\": %d}", i);
        snprintf(result, sizeof(result), "result_%d_%d", td->thread_id, i);
        tool_cache_store(td->cache, name, args, result, 1, tool_cache_snapshot_mtime(args));
        tool_cache_lookup(td->cache, name, args);
    }
    return NULL;
}

void test_tool_cache_thread_safety(void) {
    ToolCache *cache = tool_cache_create();
    TEST_ASSERT_NOT_NULL(cache);

    pthread_t threads[CACHE_THREADS];
    struct cache_thread_data tdata[CACHE_THREADS];

    for (int i = 0; i < CACHE_THREADS; i++) {
        tdata[i].cache = cache;
        tdata[i].thread_id = i;
        pthread_create(&threads[i], NULL, cache_hammer, &tdata[i]);
    }
    for (int i = 0; i < CACHE_THREADS; i++) {
        pthread_join(threads[i], NULL);
    }

    TEST_ASSERT_TRUE(cache->count > 0);

    tool_cache_destroy(cache);
}

void test_non_thread_safe_falls_back_to_serial(void) {
    /* Register a non-thread-safe tool */
    ToolFunction unsafe = {0};
    unsafe.name = strdup("unsafe_tool");
    unsafe.description = strdup("not thread safe");
    unsafe.execute_func = slow_tool_execute;
    unsafe.thread_safe = 0;
    ToolFunctionArray_push(&session.tools.functions, unsafe);

    ToolCall calls[2] = {
        make_call("c1", "slow_a", "{\"ms\": 100}"),
        make_call("c2", "unsafe_tool", "{\"ms\": 100}")
    };
    ToolResult results[2] = {0};
    int executed = 0;

    int64_t start = time_ms();
    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);
    int64_t elapsed = time_ms() - start;

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_INT(1, results[0].success);
    TEST_ASSERT_EQUAL_INT(1, results[1].success);
    /* Serial: should take ~200ms (100+100), not ~100ms */
    TEST_ASSERT_GREATER_OR_EQUAL_INT64(180, elapsed);

    free_calls(calls, 2);
    free_results(results, 2);
}

void test_oversized_result_is_capped(void) {
    ToolCall calls[1] = { make_call("c1", "big", NULL) };
    ToolResult results[1] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 1, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(0, rc);
    const char *r = results[0].result;
    TEST_ASSERT_NOT_NULL(r);
    size_t len = strlen(r);
    const char *marker = strstr(r, "\n[... ");
    const char *marker_end = marker ? strstr(marker, " ...]\n") : NULL;
    TEST_ASSERT_NOT_NULL(marker_end);
    TEST_ASSERT_EQUAL_size_t(32768, len - (size_t)(marker_end + 6 - marker));
    TEST_ASSERT_EQUAL_CHAR('H', r[0]);
    TEST_ASSERT_EQUAL_CHAR('T', r[len - 1]);
    TEST_ASSERT_NOT_NULL(strstr(r, "[... 67232 bytes omitted; full output: "));

    free_calls(calls, 1);
    free_results(results, 1);
}

void test_cap_leaves_small_result_untouched(void) {
    ToolResult result = { .result = strdup("short") };
    tool_result_apply_cap(&result, 16);
    TEST_ASSERT_EQUAL_STRING("short", result.result);
    free(result.result);
}

void test_cap_does_not_split_utf8(void) {
    /* 20 x U+00E9 (2 bytes each) = 40 bytes; odd limit forces a mid-sequence cut. */
    char buf[41];
    for (int i = 0; i < 20; i++) {
        buf[2 * i] = (char)0xC3;
        buf[2 * i + 1] = (char)0xA9;
    }
    buf[40] = '\0';
    ToolResult result = { .result = strdup(buf) };

    tool_result_apply_cap(&result, 11);

    const char *r = result.result;
    const char *marker = strstr(r, "\n[... ");
    TEST_ASSERT_NOT_NULL(marker);
    TEST_ASSERT_EQUAL_INT(0, (int)((marker - r) % 2));
    const char *tail = strstr(marker, "...]\n");
    TEST_ASSERT_NOT_NULL(tail);
    tail += 5;
    TEST_ASSERT_EQUAL_INT(0, (int)(strlen(tail) % 2));
    TEST_ASSERT_EQUAL_HEX8(0xC3, (unsigned char)tail[0]);
    TEST_ASSERT_EQUAL_INT(40, (int)((marker - r) + strlen(tail)) +
                          atoi(marker + 6));
    free(result.result);
}


static char *spill_path_from_marker(const char *r) {
    const char *p = strstr(r, "; full output: ");
    if (p == NULL) return NULL;
    p += strlen("; full output: ");
    const char *end = strstr(p, " ...]\n");
    if (end == NULL) return NULL;
    return strndup(p, (size_t)(end - p));
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    char *buf = calloc(1, 4096);
    if (buf != NULL) fread(buf, 1, 4095, f);
    fclose(f);
    return buf;
}

void test_cap_spills_full_output_and_cleanup_removes_it(void) {
    char tmp[] = "/tmp/spilltestXXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmp));
    setenv("TMPDIR", tmp, 1);

    char full[201];
    for (int i = 0; i < 200; i++) full[i] = (char)('a' + i % 26);
    full[200] = '\0';
    ToolResult result = { .tool_call_id = strdup("call/1:x"), .result = strdup(full) };

    tool_result_apply_cap(&result, 16);

    char *path = spill_path_from_marker(result.result);
    TEST_ASSERT_NOT_NULL(path);
    TEST_ASSERT_EQUAL_CHAR('/', path[0]);
    TEST_ASSERT_EQUAL_INT(0, strncmp(path, tmp, strlen(tmp)));
    TEST_ASSERT_NOT_NULL(strstr(path, "/scaffold-tool-output/"));
    TEST_ASSERT_NOT_NULL(strstr(path, "/call_1_x.txt"));

    struct stat st;
    TEST_ASSERT_EQUAL_INT(0, stat(path, &st));
    TEST_ASSERT_EQUAL_INT(0600, st.st_mode & 0777);
    char *contents = read_file(path);
    TEST_ASSERT_EQUAL_STRING(full, contents);
    free(contents);

    char *dir = strdup(path);
    *strrchr(dir, '/') = '\0';
    TEST_ASSERT_EQUAL_INT(0, stat(dir, &st));
    TEST_ASSERT_EQUAL_INT(0700, st.st_mode & 0777);

    tool_result_spill_cleanup();

    TEST_ASSERT_NOT_EQUAL(0, stat(path, &st));
    TEST_ASSERT_NOT_EQUAL(0, stat(dir, &st));

    char root[sizeof(tmp) + 32];
    snprintf(root, sizeof(root), "%s/scaffold-tool-output", tmp);
    rmdir(root);
    rmdir(tmp);
    unsetenv("TMPDIR");
    free(dir);
    free(path);
    free(result.tool_call_id);
    free(result.result);
}

static void make_pid_dir(const char *root, pid_t pid, char *out, size_t n) {
    snprintf(out, n, "%s/%d", root, (int)pid);
    TEST_ASSERT_EQUAL_INT(0, mkdir(out, 0700));
    char file[512];
    snprintf(file, sizeof(file), "%s/c1.txt", out);
    int fd = open(file, O_WRONLY | O_CREAT, 0600);
    TEST_ASSERT_TRUE(fd >= 0);
    close(fd);
}

void test_sweep_removes_only_dead_pid_dirs(void) {
    char tmp[] = "/tmp/spillsweepXXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmp));
    setenv("TMPDIR", tmp, 1);
    char root[sizeof(tmp) + 32];
    snprintf(root, sizeof(root), "%s/scaffold-tool-output", tmp);
    TEST_ASSERT_EQUAL_INT(0, mkdir(root, 0700));

    pid_t dead = fork();
    TEST_ASSERT_TRUE(dead >= 0);
    if (dead == 0) _exit(0);
    waitpid(dead, NULL, 0);

    char dead_dir[256], live_dir[256], own_dir[256], other[256];
    make_pid_dir(root, dead, dead_dir, sizeof(dead_dir));
    make_pid_dir(root, getppid(), live_dir, sizeof(live_dir));
    make_pid_dir(root, getpid(), own_dir, sizeof(own_dir));
    snprintf(other, sizeof(other), "%s/notapid", root);
    TEST_ASSERT_EQUAL_INT(0, mkdir(other, 0700));

    tool_result_spill_sweep_stale();

    struct stat st;
    TEST_ASSERT_NOT_EQUAL(0, stat(dead_dir, &st));
    TEST_ASSERT_EQUAL_INT(0, stat(live_dir, &st));
    TEST_ASSERT_EQUAL_INT(0, stat(own_dir, &st));
    TEST_ASSERT_EQUAL_INT(0, stat(other, &st));

    char f[512];
    snprintf(f, sizeof(f), "%s/c1.txt", live_dir);
    unlink(f);
    rmdir(live_dir);
    tool_result_spill_cleanup();
    rmdir(other);
    rmdir(root);
    rmdir(tmp);
    unsetenv("TMPDIR");
}

void test_cap_keeps_plain_marker_when_spill_fails(void) {
    setenv("TMPDIR", "/dev/null", 1);
    char full[101];
    memset(full, 'z', 100);
    full[100] = '\0';
    ToolResult result = { .tool_call_id = strdup("c9"), .result = strdup(full) };

    tool_result_apply_cap(&result, 16);

    TEST_ASSERT_NULL(strstr(result.result, "full output"));
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\n[... 84 bytes omitted ...]\n"));
    unsetenv("TMPDIR");
    free(result.tool_call_id);
    free(result.result);
}


static int cancelling_tool_execute(const ToolCall *call, ToolResult *result) {
    interrupt_handler_trigger();
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = strdup("{\"cancelled\": true}");
    result->success = 0;
    return 0;
}

void test_serial_batch_skips_tools_after_interrupt(void) {
    ToolFunction cancelling = {0};
    cancelling.name = strdup("cancelling_tool");
    cancelling.description = strdup("latches the interrupt like a Ctrl-C mid-call");
    cancelling.execute_func = cancelling_tool_execute;
    cancelling.thread_safe = 0;
    ToolFunctionArray_push(&session.tools.functions, cancelling);
    register_recording_tool(&session.tools, "write_file");
    g_unprompted_runs = 0;

    ToolCall calls[2] = {
        make_call("c1", "cancelling_tool", "{}"),
        make_call("c2", "write_file", "{\"path\": \"/tmp/x\", \"content\": \"x\"}")
    };
    ToolResult results[2] = {0};
    int executed = 0;

    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);

    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_unprompted_runs,
        "a tool queued after a cancelled one must not run");
    TEST_ASSERT_EQUAL_INT(0, results[1].success);
    TEST_ASSERT_NOT_NULL(strstr(results[1].result, "\"interrupted\""));

    free_calls(calls, 2);
    free_results(results, 2);
}
/* A Ctrl+C that cut the pre_tool_execute hook short leaves the tool unrun,
 * so a policy plugin cannot be skipped by pressing it. */
void test_dispatch_does_not_start_tool_after_interrupt(void) {
    register_recording_tool(&session.tools, "write_file");
    g_unprompted_runs = 0;
    ToolCall call = make_call("c1", "write_file", "{\"path\": \"/tmp/x\", \"content\": \"x\"}");
    ToolResult result = {0};

    interrupt_handler_trigger();
    tool_batch_dispatch(&session, &call, &result);

    TEST_ASSERT_EQUAL_INT(0, g_unprompted_runs);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_EQUAL_STRING("c1", result.tool_call_id);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"interrupted\""));
    free_calls(&call, 1);
    free_results(&result, 1);
}

/* Another worker in the batch may acknowledge the interrupt first; the tool
 * still must not start. */
void test_dispatch_does_not_start_tool_after_acknowledged_interrupt(void) {
    register_recording_tool(&session.tools, "write_file");
    g_unprompted_runs = 0;
    ToolCall call = make_call("c1", "write_file", "{\"path\": \"/tmp/x\", \"content\": \"x\"}");
    ToolResult result = {0};

    interrupt_handler_trigger();
    interrupt_acknowledge();
    tool_batch_dispatch(&session, &call, &result);

    TEST_ASSERT_EQUAL_INT(0, g_unprompted_runs);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"interrupted\""));
    free_calls(&call, 1);
    free_results(&result, 1);
}

/* Read end of a pipe standing in for the terminal; the watcher tool scans it
 * for the instant tool's result line while the batch is still running. */
static int g_display_fd = -1;
static int g_watcher_saw_instant = 0;

static int instant_tool_execute(const ToolCall *call, ToolResult *result) {
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = strdup("{\"ok\": true}");
    result->success = 1;
    return 0;
}

static int watcher_tool_execute(const ToolCall *call, ToolResult *result) {
    char seen[4096] = {0};
    size_t len = 0;
    int64_t deadline = time_ms() + 2000;
    while (!g_watcher_saw_instant && time_ms() < deadline && len < sizeof(seen) - 1) {
        ssize_t n = read(g_display_fd, seen + len, sizeof(seen) - 1 - len);
        if (n > 0) {
            len += (size_t)n;
            seen[len] = '\0';
            g_watcher_saw_instant = strstr(seen, "instant_tool") != NULL;
        } else {
            usleep(5000);
        }
    }
    result->tool_call_id = call->id ? strdup(call->id) : NULL;
    result->result = strdup("{\"ok\": true}");
    result->success = 1;
    return 0;
}

static void register_test_tool(ToolRegistry *reg, const char *name,
                          int (*fn)(const ToolCall *, ToolResult *), int thread_safe) {
    ToolFunction func = {0};
    func.name = strdup(name);
    func.description = strdup("test tool");
    func.execute_func = fn;
    func.thread_safe = thread_safe;
    ToolFunctionArray_push(&reg->functions, func);
}

static void assert_instant_result_shown_before_batch_ends(int thread_safe) {
    register_test_tool(&session.tools, "instant_tool", instant_tool_execute, thread_safe);
    register_test_tool(&session.tools, "watcher_tool", watcher_tool_execute, thread_safe);

    int fds[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(fds));
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    fflush(stdout);
    int saved_stdout = dup(STDOUT_FILENO);
    dup2(fds[1], STDOUT_FILENO);
    setvbuf(stdout, NULL, _IONBF, 0);
    g_display_fd = fds[0];
    g_watcher_saw_instant = 0;

    ToolCall calls[2] = {
        make_call("c1", "instant_tool", "{}"),
        make_call("c2", "watcher_tool", "{}")
    };
    ToolResult results[2] = {0};
    int executed = 0;
    int rc = tool_batch_execute(&batch_ctx, calls, 2, results, NULL, &executed);

    fflush(stdout);
    dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdout);
    close(fds[0]);
    close(fds[1]);
    g_display_fd = -1;

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, executed);
    TEST_ASSERT_TRUE_MESSAGE(g_watcher_saw_instant,
        "a finished tool's result must show while the rest of its batch runs");

    free_calls(calls, 2);
    free_results(results, 2);
}

void test_parallel_result_shown_when_its_tool_finishes(void) {
    assert_instant_result_shown_before_batch_ends(1);
}

void test_serial_result_shown_when_its_tool_finishes(void) {
    assert_instant_result_shown_before_batch_ends(0);
}

void test_null_context_returns_error(void) {
    int executed = 0;
    ToolResult results[1] = {0};
    ToolCall calls[1] = { make_call("c1", "slow_a", NULL) };

    int rc = tool_batch_execute(NULL, calls, 1, results, NULL, &executed);
    TEST_ASSERT_EQUAL_INT(-1, rc);

    free_calls(calls, 1);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_parallel_two_tools_faster_than_sequential);
    RUN_TEST(test_three_tools_parallel);
    RUN_TEST(test_single_tool_inline);
    RUN_TEST(test_compact_mode_parallel);
    RUN_TEST(test_results_in_correct_slots);
    RUN_TEST(test_formerly_gated_tools_run_without_approval);
    RUN_TEST(test_multiple_subagents_in_one_batch_all_run);
    RUN_TEST(test_non_thread_safe_falls_back_to_serial);
    RUN_TEST(test_serial_batch_skips_tools_after_interrupt);
    RUN_TEST(test_dispatch_does_not_start_tool_after_interrupt);
    RUN_TEST(test_dispatch_does_not_start_tool_after_acknowledged_interrupt);
    RUN_TEST(test_parallel_result_shown_when_its_tool_finishes);
    RUN_TEST(test_serial_result_shown_when_its_tool_finishes);
    RUN_TEST(test_tool_cache_thread_safety);
    RUN_TEST(test_null_context_returns_error);
    RUN_TEST(test_oversized_result_is_capped);
    RUN_TEST(test_cap_leaves_small_result_untouched);
    RUN_TEST(test_cap_does_not_split_utf8);
    RUN_TEST(test_cap_spills_full_output_and_cleanup_removes_it);
    RUN_TEST(test_cap_keeps_plain_marker_when_spill_fails);
    RUN_TEST(test_sweep_removes_only_dead_pid_dirs);
    return UNITY_END();
}
