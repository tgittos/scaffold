#include "unity.h"
#include "tools/python_tool.h"
#include "tools/python_tool_files.h"
#include "tools/sys_python.h"
#include "lib/tools/tools_system.h"
#include "lib/agent/tool_batch_executor.h"
#include "lib/agent/session.h"
#include "lib/tools/background_task.h"
#include "services/services.h"
#include "util/app_home.h"
#include "util/interrupt.h"
#include "../test_fs_utils.h"
#include <cJSON.h>
#include <mbedtls/sha256.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

static ToolRegistry registry;

void setUp(void) {
    app_home_init(NULL);
    init_tool_registry(&registry);
}

void tearDown(void) {
    cleanup_tool_registry(&registry);
    /* Self-healing: an assertion failure longjmps out of a test and
     * skips its inline cleanup, which would leave
     * tool_files_initialized set and make the next test's
     * python_init_tool_files() a no-op. */
    python_cleanup_tool_files();
    app_home_cleanup();
    /* A failed assertion between interrupt_handler_trigger() and
     * interrupt_clear() longjmps past the clear; don't leak the flag. */
    interrupt_clear();
}

// Test that the Python interpreter initializes correctly
void test_python_interpreter_init_succeeds(void) {
    // Should already be initialized from the test main
    TEST_ASSERT_TRUE(python_interpreter_is_initialized());
}

// Test tool registration and execution through the tool registry
void test_python_tool_through_registry(void) {
    TEST_ASSERT_EQUAL_INT(0, register_python_tool(&registry));
    TEST_ASSERT_EQUAL_INT(1, registry.functions.count);
    TEST_ASSERT_EQUAL_STRING("python", registry.functions.data[0].name);

    ToolCall call = {
        .id = "registry-test-1",
        .name = "python",
        .arguments = "{\"code\": \"print(2 + 2)\"}"
    };
    ToolResult result = {0};

    TEST_ASSERT_EQUAL_INT(0, execute_python_tool_call(&call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"stdout\":\"4"));

    free(result.tool_call_id);
    free(result.result);
}

// Test basic code execution
void test_python_execute_basic_code(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("print('Hello from Python!')");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "Hello from Python!"));
    TEST_ASSERT_EQUAL_INT(0, result.timed_out);

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

void test_python_sqlite3_module(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("import sqlite3\n"
                         "db = sqlite3.connect(':memory:')\n"
                         "print('rows', db.execute('select 6 * 7').fetchone()[0])");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_code(&params, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "rows 42"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test state persistence across calls
void test_python_state_persists(void) {
    // First call: define a variable
    PythonExecutionParams params1 = {0};
    params1.code = strdup("my_persistent_var = 42");
    params1.timeout_seconds = 30;

    PythonExecutionResult result1 = {0};
    int ret1 = execute_python_code(&params1, &result1);

    TEST_ASSERT_EQUAL_INT(0, ret1);
    TEST_ASSERT_EQUAL_INT(1, result1.success);

    cleanup_python_params(&params1);
    cleanup_python_result(&result1);

    // Second call: use the variable
    PythonExecutionParams params2 = {0};
    params2.code = strdup("print(my_persistent_var * 2)");
    params2.timeout_seconds = 30;

    PythonExecutionResult result2 = {0};
    int ret2 = execute_python_code(&params2, &result2);

    TEST_ASSERT_EQUAL_INT(0, ret2);
    TEST_ASSERT_EQUAL_INT(1, result2.success);
    TEST_ASSERT_NOT_NULL(result2.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result2.stdout_output, "84"));

    cleanup_python_params(&params2);
    cleanup_python_result(&result2);
}

// Test function persistence
void test_python_function_persists(void) {
    // First call: define a function
    PythonExecutionParams params1 = {0};
    params1.code = strdup("def double(x):\n    return x * 2");
    params1.timeout_seconds = 30;

    PythonExecutionResult result1 = {0};
    int ret1 = execute_python_code(&params1, &result1);

    TEST_ASSERT_EQUAL_INT(0, ret1);
    TEST_ASSERT_EQUAL_INT(1, result1.success);

    cleanup_python_params(&params1);
    cleanup_python_result(&result1);

    // Second call: use the function
    PythonExecutionParams params2 = {0};
    params2.code = strdup("print(double(21))");
    params2.timeout_seconds = 30;

    PythonExecutionResult result2 = {0};
    int ret2 = execute_python_code(&params2, &result2);

    TEST_ASSERT_EQUAL_INT(0, ret2);
    TEST_ASSERT_EQUAL_INT(1, result2.success);
    TEST_ASSERT_NOT_NULL(result2.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result2.stdout_output, "42"));

    cleanup_python_params(&params2);
    cleanup_python_result(&result2);
}

// Test exception handling
void test_python_exception_handling(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("raise ValueError('Test exception message')");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.exception);
    TEST_ASSERT_NOT_NULL(strstr(result.exception, "ValueError"));
    TEST_ASSERT_NOT_NULL(strstr(result.exception, "Test exception message"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test that interpreter state is preserved after exception
void test_python_state_after_exception(void) {
    // Define a variable
    PythonExecutionParams params1 = {0};
    params1.code = strdup("recovery_var = 123");
    params1.timeout_seconds = 30;

    PythonExecutionResult result1 = {0};
    execute_python_code(&params1, &result1);
    cleanup_python_params(&params1);
    cleanup_python_result(&result1);

    // Cause an exception
    PythonExecutionParams params2 = {0};
    params2.code = strdup("1/0");
    params2.timeout_seconds = 30;

    PythonExecutionResult result2 = {0};
    execute_python_code(&params2, &result2);
    TEST_ASSERT_EQUAL_INT(0, result2.success);
    cleanup_python_params(&params2);
    cleanup_python_result(&result2);

    // Variable should still exist
    PythonExecutionParams params3 = {0};
    params3.code = strdup("print(recovery_var)");
    params3.timeout_seconds = 30;

    PythonExecutionResult result3 = {0};
    execute_python_code(&params3, &result3);

    TEST_ASSERT_EQUAL_INT(1, result3.success);
    TEST_ASSERT_NOT_NULL(result3.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result3.stdout_output, "123"));

    cleanup_python_params(&params3);
    cleanup_python_result(&result3);
}

// Test timeout (with short timeout)
void test_python_timeout(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("import time; time.sleep(10)");
    params.timeout_seconds = 1;  // 1 second timeout

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_EQUAL_INT(1, result.timed_out);

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test stdlib import (json module)
void test_python_stdlib_json(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("import json; print(json.dumps({'key': 'value'}))");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, "json import should succeed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "key"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test stdlib import (math module)
void test_python_stdlib_math(void) {
    PythonExecutionParams params = {0};
    params.code = strdup("import math; print(int(math.sqrt(144)))");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "12"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

/* Capture buffer for the shell progress-hook test. */
#define MAX_PROGRESS_LINES 16
static char g_progress_lines[MAX_PROGRESS_LINES][256];
static int g_progress_count = 0;

static void capture_progress(const char *line) {
    if (line != NULL && g_progress_count < MAX_PROGRESS_LINES) {
        strncpy(g_progress_lines[g_progress_count], line, 255);
        g_progress_lines[g_progress_count][255] = '\0';
        g_progress_count++;
    }
}

// Test that the shell tool streams output lines to the progress hook in order
void test_shell_reports_progress_lines(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    g_progress_count = 0;
    sys_python_set_progress_sink_for_test(capture_progress);

    ToolCall call = {
        .id = "shell-progress",
        .name = "shell",
        .arguments = "{\"command\": \"printf 'a\\nb\\n'\"}"
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));

    sys_python_set_progress_sink_for_test(NULL);

    TEST_ASSERT_EQUAL_INT_MESSAGE(2, g_progress_count,
        "Shell tool must report exactly two progress lines for printf 'a\\nb\\n'");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("a", g_progress_lines[0],
        "First progress line must be 'a'");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("b", g_progress_lines[1],
        "Second progress line must be 'b'");

    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "a\\nb\\n"),
        "Returned stdout must remain byte-identical ('a\\nb\\n')");

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

// Test that a NUL byte in output neither kills the reader nor drops later lines
void test_shell_progress_survives_nul_byte(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    g_progress_count = 0;
    sys_python_set_progress_sink_for_test(capture_progress);

    ToolCall call = {
        .id = "shell-nul",
        .name = "shell",
        .arguments = "{\"command\": \"printf 'a\\\\000b\\\\nc\\\\n'\"}"
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));

    sys_python_set_progress_sink_for_test(NULL);

    TEST_ASSERT_EQUAL_INT(2, g_progress_count);
    TEST_ASSERT_EQUAL_STRING("ab", g_progress_lines[0]);
    TEST_ASSERT_EQUAL_STRING("c", g_progress_lines[1]);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "c\\n"), result.result);

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

// Test that CRLF and bare CR line endings are normalised to LF
void test_shell_normalises_crlf_line_endings(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    g_progress_count = 0;
    sys_python_set_progress_sink_for_test(capture_progress);

    ToolCall call = {
        .id = "shell-crlf",
        .name = "shell",
        .arguments = "{\"command\": \"printf 'a\\\\r\\\\nb\\\\rc\\\\n'\"}"
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));

    sys_python_set_progress_sink_for_test(NULL);

    TEST_ASSERT_EQUAL_INT_MESSAGE(3, g_progress_count,
        "CRLF and bare CR must split lines like universal newlines");
    TEST_ASSERT_EQUAL_STRING("a", g_progress_lines[0]);
    TEST_ASSERT_EQUAL_STRING("b", g_progress_lines[1]);
    TEST_ASSERT_EQUAL_STRING("c", g_progress_lines[2]);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "a\\nb\\nc\\n"),
        result.result);
    TEST_ASSERT_NULL_MESSAGE(strstr(result.result, "\\r"),
        "Returned stdout must not keep carriage returns");

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

static ToolResult run_shell(const char* arguments) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    ToolCall call = {.id = "shell-bg", .name = "shell", .arguments = (char*)arguments};
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));
    TEST_ASSERT_NOT_NULL(result.result);
    return result;
}

void test_shell_background_refused_without_repl(void) {
    ToolResult result = run_shell("{\"command\": \"true\", \"run_in_background\": true}");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.success, result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "interactive REPL"), result.result);
    free(result.tool_call_id);
    free(result.result);
}

void test_shell_background_returns_task_id(void) {
    Services* services = services_create_empty();
    TEST_ASSERT_EQUAL_INT(0, register_background_task_tools(&registry, services));
    ToolResult result = run_shell("{\"command\": \"sleep 30\", \"run_in_background\": true}");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "\"task_id\": \"task-"), result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, ".log\""), result.result);
    free(result.tool_call_id);
    free(result.result);
    background_tasks_cleanup();
    services_destroy(services);
}

/* A foreground command that invokes sleep is refused before it runs when
 * background tasks are available (the interactive REPL, registered here), and
 * the error tells the model to use the background task instead. */
void test_shell_rejects_foreground_sleep(void) {
    Services* services = services_create_empty();
    TEST_ASSERT_EQUAL_INT(0, register_background_task_tools(&registry, services));
    const char* commands[] = {
        "sleep 30",
        "sleep 2; echo hi",
        "cd /tmp && sleep 2",
        "/bin/sleep 2",
        "for i in 1 2; do sleep 1; echo $i; done",
        "sh -c 'sleep 2'",
        "python3 -c 'import time; time.sleep(2)'",
        "2>/dev/null sleep 2",
        "sudo sleep 2",
        "timeout 5 sleep 2",
        "nice -n 5 sleep 2",
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        char args[512];
        snprintf(args, sizeof(args), "{\"command\": \"%s\"}", commands[i]);
        ToolResult result = run_shell(args);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.success, result.result);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "run_in_background=true"), result.result);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "background task"), result.result);
        TEST_ASSERT_NULL_MESSAGE(strstr(result.result, "\"timed_out\": true"), result.result);
        free(result.tool_call_id);
        free(result.result);
        python_cleanup_tool_files();
    }
    background_tasks_cleanup();
    services_destroy(services);
}

/* sleep as an ordinary argument or inside a heredoc body is not an
 * invocation and still runs. */
void test_shell_allows_sleep_as_argument(void) {
    ToolResult result = run_shell("{\"command\": \"echo sleep 2\"}");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "sleep 2"), result.result);
    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();

    char tmp[64];
    snprintf(tmp, sizeof(tmp), "/tmp/scaffold_heredoc_%d.sh", (int)getpid());
    unlink(tmp);
    char args[512];
    snprintf(args, sizeof(args),
             "{\"command\": \"cat > %s <<'EOF'\\nsleep 2\\necho hi\\nEOF\"}", tmp);
    result = run_shell(args);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
    unlink(tmp);
}

/* Without background tasks (one-shot, subagents) the advice would not work,
 * so a foreground sleep is allowed. */
void test_shell_allows_sleep_without_background_tasks(void) {
    background_tasks_cleanup();
    ToolResult result = run_shell("{\"command\": \"sleep 1\"}");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.result, "\"exit_code\": 0"), result.result);
    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

// Test that shell tool exit_code propagates to result->success
void test_shell_tool_exit_code_propagates(void) {
    // Initialize tool files
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    // Create a registry and register tools
    ToolRegistry shell_registry;
    init_tool_registry(&shell_registry);
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&shell_registry));

    // Test 1: Command that exits 0 should have success=1
    ToolCall call_success = {
        .id = "shell-exit-0",
        .name = "shell",
        .arguments = "{\"command\": \"true\"}"
    };
    ToolResult result_success = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call_success, &result_success));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result_success.success,
        "Shell command 'true' (exit 0) should report success=1");
    TEST_ASSERT_NOT_NULL(result_success.result);
    TEST_ASSERT_NOT_NULL(strstr(result_success.result, "\"exit_code\": 0"));
    free(result_success.tool_call_id);
    free(result_success.result);

    // Test 2: Command that exits non-zero should have success=0
    ToolCall call_fail = {
        .id = "shell-exit-1",
        .name = "shell",
        .arguments = "{\"command\": \"false\"}"
    };
    ToolResult result_fail = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call_fail, &result_fail));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result_fail.success,
        "Shell command 'false' (exit 1) should report success=0");
    TEST_ASSERT_NOT_NULL(result_fail.result);
    TEST_ASSERT_NOT_NULL(strstr(result_fail.result, "\"exit_code\": 1"));
    free(result_fail.tool_call_id);
    free(result_fail.result);

    // Test 3: Command with specific exit code
    ToolCall call_exit42 = {
        .id = "shell-exit-42",
        .name = "shell",
        .arguments = "{\"command\": \"exit 42\"}"
    };
    ToolResult result_exit42 = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call_exit42, &result_exit42));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result_exit42.success,
        "Shell command 'exit 42' should report success=0");
    TEST_ASSERT_NOT_NULL(result_exit42.result);
    TEST_ASSERT_NOT_NULL(strstr(result_exit42.result, "\"exit_code\": 42"));
    free(result_exit42.tool_call_id);
    free(result_exit42.result);

    // Test 4: Output that is not UTF-8 is still returned
    ToolCall call_binary = {
        .id = "shell-binary",
        .name = "shell",
        .arguments = "{\"command\": \"printf 'a\\\\370b\\\\n'\"}"
    };
    ToolResult result_binary = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call_binary, &result_binary));
    TEST_ASSERT_NOT_NULL(result_binary.result);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result_binary.success, result_binary.result);
    TEST_ASSERT_NOT_NULL(strstr(result_binary.result, "\"exit_code\": 0"));
    free(result_binary.tool_call_id);
    free(result_binary.result);

    cleanup_tool_registry(&shell_registry);
    python_cleanup_tool_files();
}

static long elapsed_ms(const struct timespec *t0, const struct timespec *t1) {
    return (t1->tv_sec - t0->tv_sec) * 1000 + (t1->tv_nsec - t0->tv_nsec) / 1000000;
}

/* Runs one tool call on its own thread and writes a byte to done_fd when it
 * returns, so the caller can wait for it with a bound. */
typedef struct {
    int (*execute)(const ToolCall *, ToolResult *);
    ToolCall call;
    ToolResult result;
    int done_fd;
} ToolWorker;

static void *run_tool_worker(void *arg) {
    ToolWorker *w = (ToolWorker *)arg;
    w->execute(&w->call, &w->result);
    (void)!write(w->done_fd, "d", 1);
    return NULL;
}

static int wait_readable(int fd, int timeout_ms) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    return poll(&p, 1, timeout_ms) == 1;
}

/* Bound far above the expected time: a cancelled tool returns in
 * milliseconds, one that ignores the cancel never does. */
#define CANCEL_BOUND_MS 30000

/* Starts the worker and, `presses` times, waits for a byte on ready_fd and
 * raises the interrupt, then waits for the tool to return. A tool that never
 * returns cannot be joined, so the process cannot continue. */
static void cancel_running_tool(ToolWorker *w, int ready_fd, int presses) {
    int done[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(done));
    w->done_fd = done[1];
    pthread_t thread;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, run_tool_worker, w));
    for (int i = 0; i < presses; i++) {
        char byte;
        if (!wait_readable(ready_fd, CANCEL_BOUND_MS) || read(ready_fd, &byte, 1) != 1) {
            printf("%s:%d:%s:FAIL: tool never reached press %d\n", __FILE__, __LINE__, __func__, i + 1);
            fflush(stdout);
            _exit(1);
        }
        interrupt_handler_trigger();
    }
    if (!wait_readable(done[0], CANCEL_BOUND_MS)) {
        printf("%s:%d:%s:FAIL: tool ignored the interrupt\n", __FILE__, __LINE__, __func__);
        fflush(stdout);
        _exit(1);
    }
    pthread_join(thread, NULL);
    interrupt_clear();
    close(done[0]);
    close(done[1]);
}

static int g_progress_ready_fd = -1;

static void signal_progress_ready(const char *line) {
    (void)line;
    (void)!write(g_progress_ready_fd, "r", 1);
}

/* Creates a unique path that does not exist yet, for a command to create. */
/* A shell script that sleeps N seconds: shell tool commands that need a slow
 * process run `sh <path>` so the command line itself does not invoke sleep
 * (which the shell tool refuses in the foreground). */
static int make_delay_script(int seconds, char *path, size_t size) {
    snprintf(path, size, "/tmp/scaffold_delay_XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(path);
        return -1;
    }
    fprintf(f, "#!/bin/sh\nexec sleep %d\n", seconds);
    fclose(f);
    chmod(path, 0755);
    return 0;
}

static int make_sentinel_path(const char *prefix, char *path, size_t size) {
    snprintf(path, size, "/tmp/%s_XXXXXX", prefix);
    int fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }
    close(fd);
    unlink(path);
    return 0;
}

/* A background process that still holds the pipes past the join timeout must
 * not feed its later output into a progress sink or the captured result. */
void test_shell_orphaned_reader_stops_after_join_timeout(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    g_progress_count = 0;
    sys_python_set_progress_sink_for_test(capture_progress);

    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(6, delay, sizeof(delay)));
    char args[256];
    snprintf(args, sizeof(args), "{\"command\": \"(sh %s; echo orphan_line) & echo start\"}", delay);
    ToolCall call = {
        .id = "sf-orphan",
        .name = "shell",
        .arguments = args
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));

    /* The tool returns at the 2s join timeout, well before the orphan writes;
     * wait past its write time with the capture sink still installed. */
    sleep(5);
    sys_python_set_progress_sink_for_test(NULL);

    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_progress_count,
        "late output from an orphaned reader must not reach the progress sink");
    TEST_ASSERT_EQUAL_STRING("start", g_progress_lines[0]);
    TEST_ASSERT_NULL_MESSAGE(strstr(result.result, "orphan_line"),
        "late output from an orphaned reader must be dropped from the result");

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
    unlink(delay);
}

/* The pipeline's subshell outlives a direct kill of sh and touches the
 * sentinel when its sleep ends; only a process-group kill prevents that. */
void test_shell_tool_cancel_kills_process_group(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    char sentinel[64];
    TEST_ASSERT_EQUAL_INT(0, make_sentinel_path("sf_cancel", sentinel, sizeof(sentinel)));
    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(4, delay, sizeof(delay)));
    char args[512];
    snprintf(args, sizeof(args),
             "{\"command\": \"(echo start; sh %s; touch %s; echo end) | cat\"}", delay, sentinel);

    int ready[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(ready));
    g_progress_ready_fd = ready[1];
    sys_python_set_progress_sink_for_test(signal_progress_ready);
    ToolWorker w = {
        .execute = execute_python_file_tool_call,
        .call = {
            .id = "sf-cancel",
            .name = "shell",
            .arguments = args
        },
    };
    cancel_running_tool(&w, ready[0], 1);
    sys_python_set_progress_sink_for_test(NULL);
    close(ready[0]);
    close(ready[1]);

    TEST_ASSERT_NOT_NULL(w.result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(w.result.result, "\"cancelled\": true"),
        "cancelled tool result must carry the cancelled marker");
    sleep(5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(sentinel, F_OK),
        "cancel must kill the whole process group");
    unlink(sentinel);

    free(w.result.tool_call_id);
    free(w.result.result);
    python_cleanup_tool_files();
}

static void write_text_file(const char *path, const char *content);

static void run_python_or_fail(const char *code) {
    PythonExecutionParams params = {0};
    params.code = strdup(code);
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;
    PythonExecutionResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_code(&params, &result));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.exception);
    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

/* killpg can fail with an OSError other than lookup/permission (e.g. a
 * platform where setsid/killpg misbehaves); the fallback must still kill the
 * process instead of escaping to the shell tool's error handler. */
void test_shell_kill_tree_falls_back_on_killpg_error(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    run_python_or_fail(
        "import os\n"
        "import subprocess\n"
        "proc = subprocess.Popen(['sleep', '30'], start_new_session=True)\n"
        "real_killpg = os.killpg\n"
        "def _fail_killpg(pgid, sig):\n"
        "    raise OSError('killpg unsupported')\n"
        "os.killpg = _fail_killpg\n"
        "try:\n"
        "    _shell_kill_tree(proc)\n"
        "finally:\n"
        "    os.killpg = real_killpg\n"
        "    if proc.poll() is None:\n"
        "        proc.kill()\n"
        "        proc.wait()\n"
        "assert proc.returncode is not None, 'fallback kill did not stop the process'\n");
    python_cleanup_tool_files();
}

/* Further Ctrl+C presses can interrupt the kill itself; the stub raises
 * KeyboardInterrupt on its first two calls, as such presses would, and the
 * group must still die. */
void test_shell_cancel_kills_group_when_kill_is_interrupted(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    run_python_or_fail(
        "_shell_kill_tree_real = _shell_kill_tree\n"
        "_shell_kill_tree_raises = [2]\n"
        "def _shell_kill_tree(proc):\n"
        "    if _shell_kill_tree_raises[0] > 0:\n"
        "        _shell_kill_tree_raises[0] -= 1\n"
        "        raise KeyboardInterrupt\n"
        "    _shell_kill_tree_real(proc)\n");
    char sentinel[64];
    TEST_ASSERT_EQUAL_INT(0, make_sentinel_path("sf_cancel_retry", sentinel, sizeof(sentinel)));
    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(4, delay, sizeof(delay)));
    char args[512];
    snprintf(args, sizeof(args),
             "{\"command\": \"(echo start; sh %s; touch %s) | cat\"}", delay, sentinel);

    int ready[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(ready));
    g_progress_ready_fd = ready[1];
    sys_python_set_progress_sink_for_test(signal_progress_ready);
    ToolWorker w = {
        .execute = execute_python_file_tool_call,
        .call = {
            .id = "sf-cancel-retry",
            .name = "shell",
            .arguments = args
        },
    };
    cancel_running_tool(&w, ready[0], 1);
    sys_python_set_progress_sink_for_test(NULL);
    close(ready[0]);
    close(ready[1]);
    run_python_or_fail(
        "assert _shell_kill_tree_raises[0] == 0\n"
        "_shell_kill_tree = _shell_kill_tree_real\n");

    TEST_ASSERT_NOT_NULL(w.result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(w.result.result, "\"cancelled\": true"), w.result.result);
    sleep(5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(sentinel, F_OK),
        "an interrupted kill must still kill the whole process group");
    unlink(sentinel);

    free(w.result.tool_call_id);
    free(w.result.result);
    python_cleanup_tool_files();
}

static void load_spin_tool(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    char path[512];
    snprintf(path, sizeof(path), "%s/spin_forever.py", python_get_tools_dir());
    write_text_file(path,
        "import os\n"
        "\n"
        "def spin_forever(ready_fd: int, spin: bool = True):\n"
        "    \"\"\"Write one byte to ready_fd, then loop in pure Python while spin.\n"
        "\n"
        "    Args:\n"
        "        ready_fd: Descriptor written once the loop starts\n"
        "        spin: Loop forever when true\n"
        "    \"\"\"\n"
        "    os.write(ready_fd, b'r')\n"
        "    while spin:\n"
        "        pass\n"
        "    return 'done'\n");
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
}

static void assert_interrupted(const ToolResult *result) {
    TEST_ASSERT_NOT_NULL(result->result);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result->success, result->result);
    TEST_ASSERT_EQUAL_STRING("{\"error\": \"interrupted\", \"message\": \"Cancelled by user\"}",
                             result->result);
}

/* Raising the interrupt stops a file tool that never polls for it, and the
 * interpreter carries no pending exception into the next call. */
void test_cancel_stops_pure_python_file_tool(void) {
    load_spin_tool();
    int ready[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(ready));
    char args[64];
    snprintf(args, sizeof(args), "{\"ready_fd\": %d}", ready[1]);
    ToolWorker w = {
        .execute = execute_python_file_tool_call,
        .call = { .id = "spin", .name = "spin_forever", .arguments = args },
    };
    cancel_running_tool(&w, ready[0], 1);
    assert_interrupted(&w.result);
    free(w.result.tool_call_id);
    free(w.result.result);

    snprintf(args, sizeof(args), "{\"ready_fd\": %d, \"spin\": false}", ready[1]);
    ToolCall next = { .id = "spin-next", .name = "spin_forever", .arguments = args };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&next, &result));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "done"));
    free(result.tool_call_id);
    free(result.result);

    close(ready[0]);
    close(ready[1]);
    python_cleanup_tool_files();
}

/* A cancelled python call reports the interrupt along with what the script
 * printed before it. */
static void assert_script_interrupted(const ToolResult *result, const char *expected_stdout) {
    TEST_ASSERT_NOT_NULL(result->result);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result->success, result->result);
    cJSON *parsed = cJSON_Parse(result->result);
    TEST_ASSERT_NOT_NULL_MESSAGE(parsed, result->result);
    TEST_ASSERT_EQUAL_STRING("interrupted", cJSON_GetObjectItem(parsed, "error")->valuestring);
    TEST_ASSERT_EQUAL_STRING("Cancelled by user", cJSON_GetObjectItem(parsed, "message")->valuestring);
    cJSON *out = cJSON_GetObjectItem(parsed, "stdout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsString(out), result->result);
    TEST_ASSERT_EQUAL_STRING(expected_stdout, out->valuestring);
    cJSON_Delete(parsed);
}

/* A script that swallows the first KeyboardInterrupt stops on the next
 * press. The ready byte is written inside the try: the test raises as soon
 * as it reads it, and an interrupt raised before the try block would kill
 * the script instead of being swallowed. */
void test_second_press_stops_script_that_swallows_interrupt(void) {
    int ready[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(ready));
    char args[320];
    snprintf(args, sizeof(args),
             "{\"code\": \"import os\\ntry:\\n    os.write(%d, b'r')\\n    while True:\\n        pass\\n"
             "except BaseException:\\n    pass\\nos.write(%d, b'r')\\nwhile True:\\n    pass\\n\", \"timeout\": 300}",
             ready[1], ready[1]);
    ToolWorker w = {
        .execute = execute_python_tool_call,
        .call = { .id = "py-swallow", .name = "python", .arguments = args },
    };
    cancel_running_tool(&w, ready[0], 2);
    assert_script_interrupted(&w.result, "");
    free(w.result.tool_call_id);
    free(w.result.result);
    close(ready[0]);
    close(ready[1]);
}

/* A KeyboardInterrupt the tool raises itself, with no cancel, is a failure
 * of the tool, not a user cancel. */
void test_file_tool_keyboard_interrupt_without_cancel_is_failure(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    char path[512];
    snprintf(path, sizeof(path), "%s/raise_interrupt.py", python_get_tools_dir());
    write_text_file(path,
        "def raise_interrupt():\n"
        "    \"\"\"Raise KeyboardInterrupt.\"\"\"\n"
        "    raise KeyboardInterrupt\n");
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    ToolCall call = { .id = "ki", .name = "raise_interrupt", .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NULL_MESSAGE(strstr(result.result, "Cancelled by user"), result.result);
    free(result.tool_call_id);
    free(result.result);
    unlink(path);
    python_cleanup_tool_files();
}

/* The python tool is stopped by the interrupt long before its timeout. */
void test_cancel_stops_python_tool_script(void) {
    int ready[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(ready));
    char args[160];
    snprintf(args, sizeof(args),
             "{\"code\": \"import os\\nprint('ran')\\nos.write(%d, b'r')\\nwhile True:\\n    pass\\n\", \"timeout\": 300}",
             ready[1]);
    ToolWorker w = {
        .execute = execute_python_tool_call,
        .call = { .id = "py-spin", .name = "python", .arguments = args },
    };
    cancel_running_tool(&w, ready[0], 1);
    assert_script_interrupted(&w.result, "ran\n");
    free(w.result.tool_call_id);
    free(w.result.result);
    close(ready[0]);
    close(ready[1]);

    ToolCall next = { .id = "py-next", .name = "python", .arguments = "{\"code\": \"print(6 * 7)\"}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_tool_call(&next, &result));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "42"));
    free(result.tool_call_id);
    free(result.result);
}

void test_shell_tool_timeout_kills_process_group(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    char sentinel[64];
    TEST_ASSERT_EQUAL_INT(0, make_sentinel_path("sf_timeout", sentinel, sizeof(sentinel)));
    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(4, delay, sizeof(delay)));
    char args[512];
    snprintf(args, sizeof(args),
             "{\"command\": \"(sh %s; touch %s) | cat\", \"timeout\": 1}", delay, sentinel);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    ToolCall call = {
        .id = "sf-timeout",
        .name = "shell",
        .arguments = args
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));
    clock_gettime(CLOCK_MONOTONIC, &t1);

    TEST_ASSERT_LESS_THAN_INT(3000, elapsed_ms(&t0, &t1));
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"timed_out\": true"));
    sleep(5);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(sentinel, F_OK),
        "timeout must kill the whole process group");
    unlink(sentinel);

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

void test_shell_tool_ignores_cleared_flag(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(1, delay, sizeof(delay)));
    char args[128];
    snprintf(args, sizeof(args), "{\"command\": \"sh %s\"}", delay);
    interrupt_handler_trigger();
    interrupt_clear();
    ToolCall call = {
        .id = "sf-cleared",
        .name = "shell",
        .arguments = args
    };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));

    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"exit_code\": 0"));
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"cancelled\": false"));

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
}

// Test that docstring Args section is parsed correctly for tool descriptions
void test_python_tool_docstring_parsing(void) {
    // Initialize tool files
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    // Load Python tool files
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    // Create a registry and register tools
    ToolRegistry file_registry;
    init_tool_registry(&file_registry);
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&file_registry));

    // Find the apply_patch tool
    int found_apply_patch = 0;
    for (size_t i = 0; i < file_registry.functions.count; i++) {
        if (strcmp(file_registry.functions.data[i].name, "apply_patch") == 0) {
            found_apply_patch = 1;

            // Check that 'patch' parameter exists with a real description
            for (int j = 0; j < file_registry.functions.data[i].parameter_count; j++) {
                if (strcmp(file_registry.functions.data[i].parameters[j].name, "patch") == 0) {
                    const char *desc = file_registry.functions.data[i].parameters[j].description;
                    TEST_ASSERT_NOT_NULL(desc);
                    TEST_ASSERT_NOT_NULL_MESSAGE(
                        strstr(desc, "patch"),
                        "patch description should mention 'patch'"
                    );
                    break;
                }
            }
            break;
        }
    }

    TEST_ASSERT_TRUE_MESSAGE(found_apply_patch, "apply_patch tool should be registered");

    cleanup_tool_registry(&file_registry);
    python_cleanup_tool_files();
}

// Test that _scaffold_sys module is importable and returns correct types
void test_sys_module_accessible(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "import _scaffold_sys\n"
        "h = _scaffold_sys.get_app_home()\n"
        "assert isinstance(h, str), f'expected str, got {type(h)}'\n"
        "p = _scaffold_sys.get_executable_path()\n"
        "assert p is None or isinstance(p, str)\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "sys module test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test that _version_key orders stable releases above pre-releases
void test_pip_version_key_ordering(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/pip.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_vk = _ns['_version_key']\n"
        "# Stable > pre-release\n"
        "assert _vk('1.0.0') > _vk('1.0.0rc1'), '1.0.0 > 1.0.0rc1'\n"
        "assert _vk('1.0.0') > _vk('1.0.0b1'), '1.0.0 > 1.0.0b1'\n"
        "assert _vk('1.0.0') > _vk('1.0.0a1'), '1.0.0 > 1.0.0a1'\n"
        "assert _vk('1.0.0') > _vk('1.0.0dev1'), '1.0.0 > 1.0.0dev1'\n"
        "# rc > beta > alpha > dev\n"
        "assert _vk('1.0.0rc1') > _vk('1.0.0b1'), 'rc > beta'\n"
        "assert _vk('1.0.0b1') > _vk('1.0.0a1'), 'beta > alpha'\n"
        "assert _vk('1.0.0a1') > _vk('1.0.0dev1'), 'alpha > dev'\n"
        "# Higher version > lower\n"
        "assert _vk('2.0.0') > _vk('1.9.9'), '2.0.0 > 1.9.9'\n"
        "assert _vk('1.1.0') > _vk('1.0.9'), '1.1.0 > 1.0.9'\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "version_key ordering failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test that _find_best_wheel selects py3-none-any and rejects native wheels
void test_pip_find_best_wheel(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/pip.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_fbw = _ns['_find_best_wheel']\n"
        "\n"
        "# Synthetic PyPI simple HTML for six\n"
        "six_html = (\n"
        "    '<a href=\"https://files.pythonhosted.org/six-1.16.0-py2.py3-none-any.whl#sha256=abc\">six-1.16.0-py2.py3-none-any.whl</a>\\n'\n"
        "    '<a href=\"https://files.pythonhosted.org/six-1.15.0-py2.py3-none-any.whl#sha256=def\">six-1.15.0-py2.py3-none-any.whl</a>\\n'\n"
        ")\n"
        "\n"
        "# Should pick latest pure-python wheel\n"
        "url, fname = _fbw(six_html, 'six', None)\n"
        "assert url is not None, 'should find a wheel'\n"
        "assert 'six-1.16.0' in fname, f'expected 1.16.0, got {fname}'\n"
        "assert '#' not in url, 'URL should have fragment stripped'\n"
        "\n"
        "# With specific version\n"
        "url2, fname2 = _fbw(six_html, 'six', '1.15.0')\n"
        "assert '1.15.0' in fname2, f'expected 1.15.0, got {fname2}'\n"
        "\n"
        "# PyPI page for numpy: only native wheels, no py3-none-any\n"
        "numpy_html = (\n"
        "    '<a href=\"https://files.pythonhosted.org/numpy-1.26.0-cp312-cp312-linux_x86_64.whl#sha256=ghi\">numpy-1.26.0-cp312-cp312-linux_x86_64.whl</a>\\n'\n"
        "    '<a href=\"https://files.pythonhosted.org/numpy-1.26.0-cp312-cp312-macosx_14_0_arm64.whl#sha256=jkl\">numpy-1.26.0-cp312-cp312-macosx_14_0_arm64.whl</a>\\n'\n"
        ")\n"
        "url3, _ = _fbw(numpy_html, 'numpy', None)\n"
        "assert url3 is None, 'numpy should have no compatible wheel'\n"
        "\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "find_best_wheel test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test that _safe_extractall rejects zip entries with path traversal
void test_pip_safe_extractall_rejects_traversal(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/pip.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_safe = _ns['_safe_extractall']\n"
        "\n"
        "import zipfile, io, tempfile, os\n"
        "\n"
        "# Create a zip with a path-traversal entry\n"
        "buf = io.BytesIO()\n"
        "with zipfile.ZipFile(buf, 'w') as zf:\n"
        "    zf.writestr('../../../tmp/evil.txt', 'malicious')\n"
        "buf.seek(0)\n"
        "\n"
        "with tempfile.TemporaryDirectory() as tmpdir:\n"
        "    with zipfile.ZipFile(buf, 'r') as zf:\n"
        "        errors = []\n"
        "        ok = _safe(zf, tmpdir, errors)\n"
        "        assert ok == False, f'expected False, got {ok}'\n"
        "        assert len(errors) > 0, 'should have error'\n"
        "        assert 'Unsafe path' in errors[0], f'unexpected error: {errors[0]}'\n"
        "\n"
        "# Create a zip with safe entries\n"
        "buf2 = io.BytesIO()\n"
        "with zipfile.ZipFile(buf2, 'w') as zf:\n"
        "    zf.writestr('pkg/module.py', 'x = 1')\n"
        "buf2.seek(0)\n"
        "\n"
        "with tempfile.TemporaryDirectory() as tmpdir:\n"
        "    with zipfile.ZipFile(buf2, 'r') as zf:\n"
        "        errors = []\n"
        "        ok = _safe(zf, tmpdir, errors)\n"
        "        assert ok == True, f'expected True, got {ok}'\n"
        "        assert len(errors) == 0, f'unexpected errors: {errors}'\n"
        "        assert os.path.exists(os.path.join(tmpdir, 'pkg', 'module.py'))\n"
        "\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "safe_extractall test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test pip_list with an empty site-packages directory
void test_pip_list_empty_site_packages(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/pip.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_pip = _ns['pip']\n"
        "\n"
        "import tempfile, os\n"
        "# Mock _scaffold_sys to return a temp dir as app home\n"
        "d = tempfile.mkdtemp()\n"
        "sp = os.path.join(d, 'site-packages')\n"
        "os.makedirs(sp)\n"
        "\n"
        "import types\n"
        "mock_sys = types.ModuleType('_scaffold_sys')\n"
        "mock_sys.get_app_home = lambda: d\n"
        "import sys\n"
        "sys.modules['_scaffold_sys'] = mock_sys\n"
        "\n"
        "result = _pip(action='list')\n"
        "assert result['count'] == 0, f'expected 0, got {result[\"count\"]}'\n"
        "assert result['packages'] == [], f'expected [], got {result[\"packages\"]}'\n"
        "\n"
        "# Clean up\n"
        "os.rmdir(sp)\n"
        "os.rmdir(d)\n"
        "del sys.modules['_scaffold_sys']\n"
        "\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "pip_list empty test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

// Test that read_file returns a dict with content, total_lines, and range
void test_read_file_returns_dict(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/read_file.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_read_file = _ns['read_file']\n"
        "\n"
        "import tempfile, os\n"
        "tf = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf.write('alpha\\nbeta\\ngamma\\ndelta\\n')\n"
        "tf.close()\n"
        "\n"
        "# Full file read\n"
        "r = _read_file(tf.name)\n"
        "assert isinstance(r, dict), f'expected dict, got {type(r)}'\n"
        "assert 'content' in r, 'missing content key'\n"
        "assert 'total_lines' in r, 'missing total_lines key'\n"
        "assert 'range' in r, 'missing range key'\n"
        "assert r['total_lines'] == 4, f'expected 4 lines, got {r[\"total_lines\"]}'\n"
        "assert r['range'] == '1-4', f'expected 1-4, got {r[\"range\"]}'\n"
        "assert r['success'] == True, 'expected success=True'\n"
        "assert '1: alpha' in r['content'], f'missing line numbers in content: {r[\"content\"][:100]}'\n"
        "assert '3: gamma' in r['content'], f'missing line 3: {r[\"content\"][:200]}'\n"
        "\n"
        "# Ranged read\n"
        "r2 = _read_file(tf.name, start_line=2, end_line=3)\n"
        "assert r2['total_lines'] == 4, 'total_lines should be full file count'\n"
        "assert r2['range'] == '2-3', f'expected 2-3, got {r2[\"range\"]}'\n"
        "assert '2: beta' in r2['content']\n"
        "assert '1: alpha' not in r2['content']\n"
        "\n"
        "# Empty file\n"
        "ef = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "ef.close()\n"
        "r3 = _read_file(ef.name)\n"
        "assert r3['total_lines'] == 0, f'expected 0, got {r3[\"total_lines\"]}'\n"
        "assert r3['range'] == '0-0', f'expected 0-0, got {r3[\"range\"]}'\n"
        "os.unlink(ef.name)\n"
        "\n"
        "# Path through a sibling directory with ..\n"
        "d, base = os.path.split(tf.name)\n"
        "r4 = _read_file(os.path.join(d, '..', os.path.basename(d), base))\n"
        "assert r4['total_lines'] == 4, f'expected 4 lines via .., got {r4}'\n"
        "\n"
        "os.unlink(tf.name)\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "read_file dict test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
    python_cleanup_tool_files();
}

// Test search_files new features: context_lines, matched_files, total_matches_found
void test_search_files_new_features(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/search_files.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_search = _ns['search_files']\n"
        "\n"
        "import tempfile, os\n"
        "td = tempfile.mkdtemp()\n"
        "fpath = os.path.join(td, 'test.txt')\n"
        "with open(fpath, 'w') as f:\n"
        "    f.write('line1 foo\\nline2 bar\\nline3 foo\\nline4 baz\\nline5 foo\\n')\n"
        "\n"
        "# Basic search\n"
        "r = _search(td, 'foo')\n"
        "assert 'total_matches_found' in r, 'missing total_matches_found'\n"
        "assert 'matched_files' in r, 'missing matched_files'\n"
        "assert r['total_matches_found'] == 3, f'expected 3 total, got {r[\"total_matches_found\"]}'\n"
        "assert len(r['matched_files']) == 1, f'expected 1 file, got {len(r[\"matched_files\"])}'\n"
        "assert fpath in r['matched_files'][0] or r['matched_files'][0].endswith('test.txt')\n"
        "\n"
        "# With context_lines\n"
        "r2 = _search(td, 'bar', context_lines=1)\n"
        "assert len(r2['results']) == 1\n"
        "m = r2['results'][0]\n"
        "assert 'surrounding_lines' in m, 'missing surrounding_lines'\n"
        "sl = m['surrounding_lines']\n"
        "assert len(sl) == 2, f'expected 2 surrounding lines, got {len(sl)}'\n"
        "# Line 2 matches 'bar', so context should include lines 1 and 3\n"
        "line_nums = [s['line_number'] for s in sl]\n"
        "assert 1 in line_nums and 3 in line_nums, f'unexpected line nums: {line_nums}'\n"
        "\n"
        "# Without context_lines, no surrounding_lines key\n"
        "r3 = _search(td, 'bar', context_lines=0)\n"
        "assert 'surrounding_lines' not in r3['results'][0]\n"
        "\n"
        "# total_matches_found with max_results\n"
        "r4 = _search(td, 'foo', max_results=1)\n"
        "assert r4['total_matches'] == 1, 'should cap results at 1'\n"
        "assert r4['total_matches_found'] >= 1, f'should count at least 1, got {r4[\"total_matches_found\"]}'\n"
        "assert r4['truncated'] == True\n"
        "\n"
        "# finditer: multiple matches on same line\n"
        "fpath2 = os.path.join(td, 'multi.txt')\n"
        "with open(fpath2, 'w') as f:\n"
        "    f.write('aaa bbb aaa\\n')\n"
        "r5 = _search(td, 'aaa', glob_filter='multi.txt')\n"
        "assert r5['total_matches_found'] == 2, f'finditer should find 2, got {r5[\"total_matches_found\"]}'\n"
        "\n"
        "# Clean up\n"
        "os.unlink(fpath)\n"
        "os.unlink(fpath2)\n"
        "os.rmdir(td)\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "search_files features test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
    python_cleanup_tool_files();
}

// Test list_dir ISO timestamps
void test_list_dir_iso_timestamps(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/list_dir.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_list_dir = _ns['list_dir']\n"
        "\n"
        "import tempfile, os\n"
        "td = tempfile.mkdtemp()\n"
        "fpath = os.path.join(td, 'hello.txt')\n"
        "with open(fpath, 'w') as f:\n"
        "    f.write('hi')\n"
        "\n"
        "r = _list_dir(td)\n"
        "assert len(r) == 1\n"
        "entry = r[0]\n"
        "mt = entry['modified_time']\n"
        "assert isinstance(mt, str), f'expected str, got {type(mt)}'\n"
        "# Should be ISO format with T separator\n"
        "assert 'T' in mt, f'expected ISO format, got {mt}'\n"
        "# Should parse as datetime\n"
        "from datetime import datetime\n"
        "datetime.fromisoformat(mt)\n"
        "\n"
        "os.unlink(fpath)\n"
        "os.rmdir(td)\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "list_dir ISO timestamp test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
    python_cleanup_tool_files();
}

// Test apply_patch basic operations
void test_apply_patch_basic(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    PythonExecutionParams params = {0};
    params.code = strdup(
        "_ns = {}\n"
        "with open('/zip/python_defaults/apply_patch.py', 'r') as f:\n"
        "    exec(f.read(), _ns)\n"
        "_apply_patch = _ns['apply_patch']\n"
        "\n"
        "import tempfile, os\n"
        "\n"
        "# --- Test 1: Basic single-hunk update (replace line) ---\n"
        "tf = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf.write('line1\\nline2\\nline3\\n')\n"
        "tf.close()\n"
        "\n"
        "patch = ('*** Begin Patch\\n'\n"
        "         '*** Update File: ' + tf.name + '\\n'\n"
        "         '@@ line1\\n'\n"
        "         ' line2\\n'\n"
        "         '-line3\\n'\n"
        "         '+line3_replaced\\n'\n"
        "         '*** End Patch')\n"
        "r = _apply_patch(patch)\n"
        "assert r['success'] == True, f'basic update failed: {r}'\n"
        "with open(tf.name) as f:\n"
        "    c = f.read()\n"
        "assert 'line3_replaced' in c, f'replacement not found: {c}'\n"
        "assert 'line1' in c, 'line1 should be preserved'\n"
        "assert 'line2' in c, 'line2 should be preserved'\n"
        "\n"
        "# --- Test 2: Multi-hunk update on same file ---\n"
        "tf2 = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf2.write('aaa\\nbbb\\nccc\\nddd\\neee\\n')\n"
        "tf2.close()\n"
        "\n"
        "patch2 = ('*** Begin Patch\\n'\n"
        "          '*** Update File: ' + tf2.name + '\\n'\n"
        "          '@@ aaa\\n'\n"
        "          '-bbb\\n'\n"
        "          '+BBB\\n'\n"
        "          '@@ ddd\\n'\n"
        "          '-eee\\n'\n"
        "          '+EEE\\n'\n"
        "          '*** End Patch')\n"
        "r2 = _apply_patch(patch2)\n"
        "assert r2['success'] == True\n"
        "with open(tf2.name) as f:\n"
        "    c2 = f.read()\n"
        "assert 'BBB' in c2 and 'EEE' in c2, f'multi-hunk failed: {c2}'\n"
        "\n"
        "# --- Test 3: Add new file ---\n"
        "new_file = tf.name + '.new'\n"
        "if os.path.exists(new_file):\n"
        "    os.unlink(new_file)\n"
        "patch3 = ('*** Begin Patch\\n'\n"
        "          '*** Add File: ' + new_file + '\\n'\n"
        "          '+new line 1\\n'\n"
        "          '+new line 2\\n'\n"
        "          '*** End Patch')\n"
        "r3 = _apply_patch(patch3)\n"
        "assert r3['success'] == True\n"
        "assert os.path.exists(new_file), 'new file should exist'\n"
        "with open(new_file) as f:\n"
        "    c3 = f.read()\n"
        "assert 'new line 1' in c3 and 'new line 2' in c3\n"
        "\n"
        "# --- Test 4: Delete file ---\n"
        "patch4 = ('*** Begin Patch\\n'\n"
        "          '*** Delete File: ' + new_file + '\\n'\n"
        "          '*** End Patch')\n"
        "r4 = _apply_patch(patch4)\n"
        "assert r4['success'] == True\n"
        "assert not os.path.exists(new_file), 'file should be deleted'\n"
        "\n"
        "# --- Test 5: Context mismatch error ---\n"
        "tf5 = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf5.write('alpha\\nbeta\\ngamma\\n')\n"
        "tf5.close()\n"
        "patch5 = ('*** Begin Patch\\n'\n"
        "          '*** Update File: ' + tf5.name + '\\n'\n"
        "          '@@ nonexistent_anchor\\n'\n"
        "          '-beta\\n'\n"
        "          '+BETA\\n'\n"
        "          '*** End Patch')\n"
        "try:\n"
        "    _apply_patch(patch5)\n"
        "    assert False, 'should have raised ValueError'\n"
        "except ValueError as e:\n"
        "    assert 'Anchor not found' in str(e), f'unexpected error: {e}'\n"
        "\n"
        "# --- Test 6: Multi-file patch ---\n"
        "tf6a = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf6a.write('file_a_line1\\nfile_a_line2\\n')\n"
        "tf6a.close()\n"
        "tf6b = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf6b.write('file_b_line1\\nfile_b_line2\\n')\n"
        "tf6b.close()\n"
        "patch6 = ('*** Begin Patch\\n'\n"
        "          '*** Update File: ' + tf6a.name + '\\n'\n"
        "          '-file_a_line1\\n'\n"
        "          '+FILE_A_LINE1\\n'\n"
        "          '*** Update File: ' + tf6b.name + '\\n'\n"
        "          '-file_b_line1\\n'\n"
        "          '+FILE_B_LINE1\\n'\n"
        "          '*** End Patch')\n"
        "r6 = _apply_patch(patch6)\n"
        "assert r6['success'] == True\n"
        "assert len(r6['files_modified']) == 2\n"
        "with open(tf6a.name) as f:\n"
        "    assert 'FILE_A_LINE1' in f.read()\n"
        "with open(tf6b.name) as f:\n"
        "    assert 'FILE_B_LINE1' in f.read()\n"
        "\n"
        "# Cleanup\n"
        "for f in [tf.name, tf2.name, tf5.name, tf6a.name, tf6b.name]:\n"
        "    if os.path.exists(f):\n"
        "        os.unlink(f)\n"
        "\n"
        "print('passed')\n"
    );
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;

    PythonExecutionResult result = {0};
    int ret = execute_python_code(&params, &result);

    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success,
        result.exception ? result.exception : "apply_patch test failed");
    TEST_ASSERT_NOT_NULL(result.stdout_output);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "passed"));

    cleanup_python_params(&params);
    cleanup_python_result(&result);
    python_cleanup_tool_files();
}

static const char *SHIPPED_APPEND_FILE_PY =
    "\"\"\"Append content to a file.\"\"\"\n"
    "\n"
    "def append_file(path: str, content: str) -> dict:\n"
    "    \"\"\"Append content to file.\n"
    "\n"
    "    Args:\n"
    "        path: Path to the file to append to\n"
    "        content: Content to append\n"
    "\n"
    "    Returns:\n"
    "        Dictionary with success status and path\n"
    "    \"\"\"\n"
    "    from pathlib import Path\n"
    "\n"
    "    p = Path(path).resolve()\n"
    "\n"
    "    # Security check - prevent directory traversal\n"
    "    if '..' in str(path):\n"
    "        raise ValueError(\"Invalid path: directory traversal not allowed\")\n"
    "\n"
    "    # Create parent directories if needed\n"
    "    p.parent.mkdir(parents=True, exist_ok=True)\n"
    "\n"
    "    # Append content\n"
    "    with open(p, 'a', encoding='utf-8') as f:\n"
    "        f.write(content)\n"
    "\n"
    "    return {\n"
    "        \"success\": True,\n"
    "        \"path\": str(p),\n"
    "        \"bytes_appended\": len(content.encode('utf-8'))\n"
    "    }\n";

static void write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(content, f);
    fclose(f);
}

static void sha256_hex_of_string(const char *content, char out[65]);
static void set_manifest_entry(const char *tools_dir, const char *filename, const char *hash);

void test_retired_default_tools_removed_only_when_unmodified(void) {
    char home[] = "/tmp/retired_tools_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], shipped[600], customized[600], user_tool[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(shipped, sizeof(shipped), "%s/append_file.py", tools_dir);
    snprintf(customized, sizeof(customized), "%s/pip_list.py", tools_dir);
    snprintf(user_tool, sizeof(user_tool), "%s/my_tool.py", tools_dir);
    write_text_file(shipped, SHIPPED_APPEND_FILE_PY);
    write_text_file(customized, "def pip_list() -> dict:\n    return {}\n");
    write_text_file(user_tool, "def my_tool() -> dict:\n    return {}\n");
    /* Manifest entries record what was installed: append_file.py is
     * unmodified, pip_list.py's entry is the shipped hash, so the
     * customized file no longer matches it. */
    char hash[65];
    sha256_hex_of_string(SHIPPED_APPEND_FILE_PY, hash);
    set_manifest_entry(tools_dir, "append_file.py", hash);
    sha256_hex_of_string("pip_list.py shipped version\n", hash);
    set_manifest_entry(tools_dir, "pip_list.py", hash);

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    struct stat st;
    TEST_ASSERT_NOT_EQUAL(0, stat(shipped, &st));
    TEST_ASSERT_EQUAL_INT(0, stat(customized, &st));
    TEST_ASSERT_EQUAL_INT(0, stat(user_tool, &st));

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

/* An older shipped read_file.py, used as stale content that a manifest
 * entry can prove is unmodified. */
static const char *SHIPPED_READ_FILE_PY =
    "\"\"\"Read file contents with optional line range.\n"
    "\n"
    "Gate: file_read\n"
    "Match: path\n"
    "\"\"\"\n"
    "\n"
    "\n"
    "def _is_traversal_path(path: str) -> bool:\n"
    "    \"\"\"Check if path contains directory traversal attempts.\"\"\"\n"
    "    parts = path.replace('\\\\', '/').split('/')\n"
    "    return '..' in parts\n"
    "\n"
    "\n"
    "def read_file(path: str, start_line: int = 1, end_line: int = None) -> dict:\n"
    "    \"\"\"Read file contents with optional line range. Use this to examine source code, configs, logs, or any text file. Prefer start_line/end_line for large files. Always read a file before editing it.\n"
    "\n"
    "    Args:\n"
    "        path: Path to the file to read\n"
    "        start_line: Starting line number (1-based, default: 1 for first line)\n"
    "        end_line: Ending line number (1-based inclusive, default: None for end of file)\n"
    "\n"
    "    Returns:\n"
    "        Dictionary with content (line-numbered text), total_lines, and range\n"
    "    \"\"\"\n"
    "    from pathlib import Path\n"
    "    import os\n"
    "\n"
    "    # Security check - prevent directory traversal\n"
    "    if _is_traversal_path(path):\n"
    "        raise ValueError(\"Invalid path: directory traversal not allowed\")\n"
    "\n"
    "    # Try to use verified file I/O for TOCTOU-safe reads\n"
    "    # This is available when approval gates have verified the path\n"
    "    content = None\n"
    "    try:\n"
    "        import _ralph_verified_io\n"
    "        if _ralph_verified_io.has_verified_context():\n"
    "            # Use the resolved path from the verified context (not re-resolving)\n"
    "            verified_path = _ralph_verified_io.get_resolved_path()\n"
    "            if verified_path and _ralph_verified_io.path_matches(path):\n"
    "                p = Path(verified_path)\n"
    "                if not p.exists():\n"
    "                    raise FileNotFoundError(f\"File not found: {path}\")\n"
    "                if not p.is_file():\n"
    "                    raise ValueError(f\"Not a file: {path}\")\n"
    "                # Check file size (1MB limit)\n"
    "                max_size = 1024 * 1024\n"
    "                if p.stat().st_size > max_size:\n"
    "                    raise ValueError(f\"File too large (>{max_size} bytes): {path}\")\n"
    "                # Use the verified file context for atomic open\n"
    "                fd = _ralph_verified_io.open_verified(str(p), 'r')\n"
    "                with os.fdopen(fd, 'r', encoding='utf-8', errors='replace') as f:\n"
    "                    content = f.read()\n"
    "    except ImportError:\n"
    "        # Module not available - fall through to standard I/O\n"
    "        pass\n"
    "    except OSError as e:\n"
    "        # Verification failed - report the error\n"
    "        raise OSError(f\"File verification failed: {e}\")\n"
    "\n"
    "    # Standard path resolution when verified context not available\n"
    "    if content is None:\n"
    "        p = Path(path).resolve()\n"
    "\n"
    "        if not p.exists():\n"
    "            raise FileNotFoundError(f\"File not found: {path}\")\n"
    "\n"
    "        if not p.is_file():\n"
    "            raise ValueError(f\"Not a file: {path}\")\n"
    "\n"
    "        # Check file size (1MB limit)\n"
    "        max_size = 1024 * 1024\n"
    "        if p.stat().st_size > max_size:\n"
    "            raise ValueError(f\"File too large (>{max_size} bytes): {path}\")\n"
    "\n"
    "    # Fall back to standard file I/O (when gates disabled or no context)\n"
    "    if content is None:\n"
    "        content = p.read_text(encoding='utf-8', errors='replace')\n"
    "\n"
    "    all_lines = content.splitlines(keepends=True)\n"
    "    total_lines = len(all_lines)\n"
    "\n"
    "    # Apply line range if specified\n"
    "    start = max(0, start_line - 1)  # Convert to 0-based\n"
    "    end = end_line if end_line is not None else total_lines\n"
    "    end = min(end, total_lines)\n"
    "    selected = all_lines[start:end]\n"
    "\n"
    "    # Build line-numbered content\n"
    "    numbered = []\n"
    "    for i, line in enumerate(selected, start=start + 1):\n"
    "        # Strip trailing newline for consistent formatting, then re-add\n"
    "        numbered.append(f\"{i}: {line.rstrip(chr(10)).rstrip(chr(13))}\")\n"
    "    numbered_content = '\\n'.join(numbered)\n"
    "    if numbered:\n"
    "        numbered_content += '\\n'\n"
    "\n"
    "    range_str = f\"{start + 1}-{end}\" if total_lines > 0 else \"0-0\"\n"
    "\n"
    "    return {\n"
    "        \"success\": True,\n"
    "        \"content\": numbered_content,\n"
    "        \"total_lines\": total_lines,\n"
    "        \"range\": range_str\n"
    "    }\n"
    ;

static char *slurp(const char *path) {
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void sha256_hex_of_string(const char *content, char out[65]) {
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const unsigned char *)content, strlen(content));
    unsigned char digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    for (int i = 0; i < 32; i++) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
}

static void manifest_file_path(const char *tools_dir, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/.scaffold-manifest.json", tools_dir);
}

static void set_manifest_entry(const char *tools_dir, const char *filename, const char *hash) {
    char path[600];
    manifest_file_path(tools_dir, path, sizeof(path));
    cJSON *root = NULL;
    FILE *f = fopen(path, "r");
    if (f != NULL) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *buf = malloc(size + 1);
        TEST_ASSERT_NOT_NULL(buf);
        size_t read = fread(buf, 1, size, f);
        fclose(f);
        buf[read] = '\0';
        root = cJSON_Parse(buf);
        free(buf);
    }
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        root = cJSON_CreateObject();
        TEST_ASSERT_NOT_NULL(root);
        cJSON_AddNumberToObject(root, "version", 1);
        cJSON_AddObjectToObject(root, "tools");
    }
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(root, "tools");
    if (!cJSON_IsObject(tools)) {
        tools = cJSON_CreateObject();
        TEST_ASSERT_NOT_NULL(tools);
        cJSON_AddItemToObject(root, "tools", tools);
    }
    cJSON_DeleteItemFromObjectCaseSensitive(tools, filename);
    cJSON_AddItemToObject(tools, filename, cJSON_CreateString(hash));
    char *text = cJSON_PrintUnformatted(root);
    TEST_ASSERT_NOT_NULL(text);
    write_text_file(path, text);
    free(text);
    cJSON_Delete(root);
}

static void manifest_entry_hash(const char *tools_dir, const char *filename, char out[65]) {
    char path[600];
    manifest_file_path(tools_dir, path, sizeof(path));
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(size + 1);
    TEST_ASSERT_NOT_NULL(buf);
    size_t read = fread(buf, 1, size, f);
    fclose(f);
    buf[read] = '\0';
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    TEST_ASSERT_NOT_NULL(root);
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(root, "tools");
    TEST_ASSERT_TRUE(cJSON_IsObject(tools));
    cJSON *entry = cJSON_GetObjectItemCaseSensitive(tools, filename);
    TEST_ASSERT_TRUE(cJSON_IsString(entry));
    strncpy(out, entry->valuestring, 64);
    out[64] = '\0';
    cJSON_Delete(root);
}

void test_unmodified_old_default_is_refreshed(void) {
    char home[] = "/tmp/refresh_tools_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], old_path[600], edited_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(old_path, sizeof(old_path), "%s/read_file.py", tools_dir);
    snprintf(edited_path, sizeof(edited_path), "%s/list_dir.py", tools_dir);
    const char *edited = "def list_dir(path: str) -> dict:\n    return {}\n";
    /* Install first so a manifest exists, then roll read_file.py back
     * to an older shipped version and record its hash in the manifest:
     * an upgrade must refresh it, while the hand-edited list_dir.py
     * (whose hash no longer matches its recorded entry) must be left
     * alone. */
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    python_cleanup_tool_files();

    write_text_file(old_path, SHIPPED_READ_FILE_PY);
    write_text_file(edited_path, edited);
    char hash[65];
    sha256_hex_of_string(SHIPPED_READ_FILE_PY, hash);
    set_manifest_entry(tools_dir, "read_file.py", hash);

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    TEST_ASSERT_NOT_NULL(strstr(slurp(old_path), "Thread-safe: true"));
    TEST_ASSERT_EQUAL_STRING(edited, slurp(edited_path));

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

/* Regression test: an install extracted before the manifest existed
 * has no manifest at all. A stale default (here an older
 * read_file.py) must still be refreshed, not mistaken for a user
 * edit, and the new manifest must record it. */
void test_stale_default_without_manifest_is_refreshed(void) {
    char home[] = "/tmp/premanifest_tools_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], read_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(read_path, sizeof(read_path), "%s/read_file.py", tools_dir);
    write_text_file(read_path, SHIPPED_READ_FILE_PY);

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    TEST_ASSERT_NOT_NULL(strstr(slurp(read_path), "Thread-safe: true"));
    char recorded[65], installed[65];
    manifest_entry_hash(tools_dir, "read_file.py", recorded);
    sha256_hex_of_string(slurp(read_path), installed);
    TEST_ASSERT_EQUAL_STRING(installed, recorded);

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

/* Regression test: a manifest that exists but has no entry for a
 * default (the state a buggy first run leaves behind) must also
 * refresh the stale file instead of preserving it forever. */
void test_stale_default_missing_manifest_entry_is_refreshed(void) {
    char home[] = "/tmp/missing_entry_tools_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], read_path[600], manifest_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(read_path, sizeof(read_path), "%s/read_file.py", tools_dir);
    manifest_file_path(tools_dir, manifest_path, sizeof(manifest_path));

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    python_cleanup_tool_files();

    write_text_file(read_path, SHIPPED_READ_FILE_PY);
    write_text_file(manifest_path, "{\"version\":1,\"tools\":{}}");

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    TEST_ASSERT_NOT_NULL(strstr(slurp(read_path), "Thread-safe: true"));
    char recorded[65], installed[65];
    manifest_entry_hash(tools_dir, "read_file.py", recorded);
    sha256_hex_of_string(slurp(read_path), installed);
    TEST_ASSERT_EQUAL_STRING(installed, recorded);

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

/* A non-string manifest entry must fail closed like any other
 * corrupt manifest: the installed file is preserved (not refreshed
 * over) and the manifest is not rewritten. */
void test_nonstring_manifest_entry_fails_closed(void) {
    char home[] = "/tmp/nonstring_manifest_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], read_path[600], manifest_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(read_path, sizeof(read_path), "%s/read_file.py", tools_dir);
    manifest_file_path(tools_dir, manifest_path, sizeof(manifest_path));

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    python_cleanup_tool_files();

    char *edited = malloc(strlen(slurp(read_path)) + 32);
    TEST_ASSERT_NOT_NULL(edited);
    strcpy(edited, slurp(read_path));
    strcat(edited, "\n# user edit\n");
    write_text_file(read_path, edited);
    free(edited);
    write_text_file(manifest_path, "{\"version\":1,\"tools\":{\"read_file.py\":123}}");

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    TEST_ASSERT_NOT_NULL(strstr(slurp(read_path), "# user edit"));
    TEST_ASSERT_NOT_NULL(strstr(slurp(manifest_path), "\"read_file.py\":123"));

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

void test_manifest_written_and_user_edits_preserved(void) {
    char home[] = "/tmp/manifest_tools_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], read_path[600], manifest_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    snprintf(read_path, sizeof(read_path), "%s/read_file.py", tools_dir);
    manifest_file_path(tools_dir, manifest_path, sizeof(manifest_path));

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    struct stat st;
    TEST_ASSERT_EQUAL_INT(0, stat(manifest_path, &st));

    char installed_hash[65], recorded_hash[65];
    sha256_hex_of_string(slurp(read_path), installed_hash);
    manifest_entry_hash(tools_dir, "read_file.py", recorded_hash);
    TEST_ASSERT_EQUAL_STRING(installed_hash, recorded_hash);

    /* Edit the installed tool, then re-init: the edit must survive
     * and the manifest entry must still hold the installed hash. */
    char *edited = malloc(strlen(slurp(read_path)) + 32);
    TEST_ASSERT_NOT_NULL(edited);
    strcpy(edited, slurp(read_path));
    strcat(edited, "\n# user edit\n");
    write_text_file(read_path, edited);
    free(edited);

    python_cleanup_tool_files();
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());

    TEST_ASSERT_NOT_NULL(strstr(slurp(read_path), "# user edit"));
    manifest_entry_hash(tools_dir, "read_file.py", recorded_hash);
    TEST_ASSERT_EQUAL_STRING(installed_hash, recorded_hash);

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

static volatile int file_tool_thread_done = 0;
static ToolResult file_tool_thread_result;

static void *run_file_tool_call(void *arg) {
    execute_python_file_tool_call((const ToolCall *)arg, &file_tool_thread_result);
    file_tool_thread_done = 1;
    return NULL;
}

void test_file_tool_runs_on_non_main_thread(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    char dir[] = "/tmp/test_gil_thread_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    char args[128];
    snprintf(args, sizeof(args), "{\"path\": \"%s\"}", dir);
    ToolCall call = { .id = "thread-list-dir", .name = "list_dir", .arguments = args };

    memset(&file_tool_thread_result, 0, sizeof(file_tool_thread_result));
    file_tool_thread_done = 0;
    pthread_t thread;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, run_file_tool_call, &call));

    for (int i = 0; i < 500 && !file_tool_thread_done; i++) {
        usleep(10000);
    }
    if (!file_tool_thread_done) {
        /* The blocked thread cannot be joined, so the process cannot continue. */
        printf("%s:%d:%s:FAIL: deadlock: GIL held by init thread\n", __FILE__, __LINE__, __func__);
        fflush(stdout);
        _exit(1);
    }
    TEST_ASSERT_TRUE_MESSAGE(file_tool_thread_done, "deadlock: GIL held by init thread");
    pthread_join(thread, NULL);

    TEST_ASSERT_EQUAL_INT(1, file_tool_thread_result.success);

    free(file_tool_thread_result.tool_call_id);
    free(file_tool_thread_result.result);
    rmdir(dir);
    python_cleanup_tool_files();
}

void test_interpreter_restart_after_gil_release(void) {
    python_interpreter_shutdown();
    TEST_ASSERT_EQUAL_INT(0, python_interpreter_init());

    ToolCall call = { .id = "restart-1", .name = "python", .arguments = "{\"code\": \"print('ok')\"}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_tool_call(&call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "ok"));

    free(result.tool_call_id);
    free(result.result);
}

#define ISOLATION_THREADS 8
#define ISOLATION_ITERATIONS 50

typedef struct {
    int index;
    int parties;
    char token[32];
    int expect_error;
    int mismatches;
    int failures;
} IsolationWorker;

static IsolationWorker isolation_workers[ISOLATION_THREADS];

static int contains_other_token(const char *text, int self) {
    for (int i = 0; i < ISOLATION_THREADS; i++) {
        if (i != self && isolation_workers[i].token[0] != '\0'
            && strstr(text, isolation_workers[i].token) != NULL) {
            return 1;
        }
    }
    return 0;
}

static void *run_isolation_worker(void *arg) {
    IsolationWorker *w = (IsolationWorker *)arg;
    char args[128];
    snprintf(args, sizeof(args), "{\"token\": \"%s\", \"parties\": %d}", w->token, w->parties);
    for (int i = 0; i < ISOLATION_ITERATIONS; i++) {
        ToolCall call = { .id = "isolation", .name = "isolation_echo", .arguments = args };
        ToolResult result = {0};
        execute_python_file_tool_call(&call, &result);
        const char *text = result.result ? result.result : "";
        if (w->expect_error) {
            if (result.success != 0 || strstr(text, "\"error\"") == NULL) w->failures++;
        } else {
            if (result.success != 1) w->failures++;
            if (strstr(text, w->token) == NULL) w->mismatches++;
        }
        if (contains_other_token(text, w->index)) w->mismatches++;
        free(result.tool_call_id);
        free(result.result);
    }
    return NULL;
}

/* The returned object's __class__ property waits on a barrier shared by all
 * successful callers. isinstance() reads __class__, so every call is held
 * while its result is being converted until all of them have produced theirs. */
static void load_isolation_tool(char *path, size_t path_size) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    snprintf(path, path_size, "%s/isolation_echo.py", python_get_tools_dir());
    write_text_file(path,
        "import threading\n"
        "\n"
        "_isolation_barriers = {}\n"
        "_isolation_lock = threading.Lock()\n"
        "\n"
        "class _IsolationEcho:\n"
        "    def __init__(self, token, barrier):\n"
        "        self.token = token\n"
        "        self.barrier = barrier\n"
        "\n"
        "    @property\n"
        "    def __class__(self):\n"
        "        self.barrier.wait(timeout=10)\n"
        "        return _IsolationEcho\n"
        "\n"
        "    def __str__(self):\n"
        "        return self.token\n"
        "\n"
        "def isolation_echo(token: str, parties: int):\n"
        "    \"\"\"Echo token, raising when it is empty.\n"
        "\n"
        "    Args:\n"
        "        token: Token to echo\n"
        "        parties: Number of concurrent successful callers\n"
        "    \"\"\"\n"
        "    if not token:\n"
        "        raise ValueError('empty token')\n"
        "    with _isolation_lock:\n"
        "        barrier = _isolation_barriers.setdefault(parties, threading.Barrier(parties))\n"
        "    return _IsolationEcho(token, barrier)\n");
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
}

static void setup_isolation_workers(int count, int error_index) {
    memset(isolation_workers, 0, sizeof(isolation_workers));
    for (int i = 0; i < count; i++) {
        isolation_workers[i].index = i;
        isolation_workers[i].parties = error_index < 0 ? count : count - 1;
        if (i == error_index) {
            isolation_workers[i].expect_error = 1;
        } else {
            snprintf(isolation_workers[i].token, sizeof(isolation_workers[i].token),
                     "TOKEN_%d_%d_X", (int)getpid(), i);
        }
    }
}

static void run_isolation_workers(int count) {
    pthread_t threads[ISOLATION_THREADS];
    for (int i = 0; i < count; i++) {
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&threads[i], NULL, run_isolation_worker, &isolation_workers[i]));
    }
    for (int i = 0; i < count; i++) {
        pthread_join(threads[i], NULL);
    }
}

static void assert_isolation_workers(int count) {
    for (int i = 0; i < count; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, isolation_workers[i].mismatches, "result carried another call's token");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, isolation_workers[i].failures, "success flag did not match the call's own outcome");
    }
}

static void finish_isolation_test(const char *tool_path, int count) {
    unlink(tool_path);
    python_cleanup_tool_files();
    assert_isolation_workers(count);
}

void test_concurrent_calls_isolate_results(void) {
    char tool_path[512];
    load_isolation_tool(tool_path, sizeof(tool_path));
    setup_isolation_workers(ISOLATION_THREADS, -1);
    run_isolation_workers(ISOLATION_THREADS);
    finish_isolation_test(tool_path, ISOLATION_THREADS);
}

void test_concurrent_calls_isolate_exceptions(void) {
    char tool_path[512];
    load_isolation_tool(tool_path, sizeof(tool_path));
    setup_isolation_workers(5, 4);
    run_isolation_workers(5);
    finish_isolation_test(tool_path, 5);
}

void test_invoke_nested_json_literals(void) {
    char home[] = "/tmp/invoke_literals_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], tool_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(tool_path, sizeof(tool_path), "%s/echo_args.py", tools_dir);
    write_text_file(tool_path,
        "def echo_args(payload: dict) -> dict:\n"
        "    \"\"\"Echo the payload back.\n"
        "\n"
        "    Args:\n"
        "        payload: Arbitrary object\n"
        "    \"\"\"\n"
        "    return {\"payload\": payload}\n");

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    ToolCall call = { .id = "echo-1", .name = "echo_args",
                      .arguments = "{\"payload\": {\"a\": true, \"b\": null}}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_file_tool_call(&call, &result));
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.success, result.result);

    cJSON *json = cJSON_Parse(result.result);
    TEST_ASSERT_NOT_NULL(json);
    cJSON *payload = cJSON_GetObjectItem(json, "payload");
    TEST_ASSERT_TRUE(cJSON_IsObject(payload));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(payload, "a")));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetObjectItem(payload, "b")));
    cJSON_Delete(json);

    free(result.tool_call_id);
    free(result.result);
    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

static int registry_thread_safe(ToolRegistry *reg, const char *name) {
    for (size_t i = 0; i < reg->functions.count; i++) {
        if (strcmp(reg->functions.data[i].name, name) == 0) {
            return reg->functions.data[i].thread_safe;
        }
    }
    return -1;
}

void test_default_tools_thread_safety(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&registry));
    TEST_ASSERT_EQUAL_INT(0, register_python_tool(&registry));

    const char *safe[] = {"read_file", "search_files", "list_dir", "show_structure",
                          "search_history", "web_fetch", "shell", "write_file", "apply_patch"};
    for (size_t i = 0; i < sizeof(safe) / sizeof(safe[0]); i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, registry_thread_safe(&registry, safe[i]), safe[i]);
    }
    TEST_ASSERT_EQUAL_INT(0, registry_thread_safe(&registry, "python"));
    TEST_ASSERT_EQUAL_INT(0, registry_thread_safe(&registry, "pip"));

    python_cleanup_tool_files();
}

void test_custom_tool_defaults_serial(void) {
    char home[] = "/tmp/custom_serial_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    char tools_dir[512], tool_path[600];
    snprintf(tools_dir, sizeof(tools_dir), "%s/tools", home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tools_dir, 0755));
    snprintf(tool_path, sizeof(tool_path), "%s/plain_tool.py", tools_dir);
    write_text_file(tool_path,
        "\"\"\"Plain tool.\n"
        "\n"
        "Match: x\n"
        "\"\"\"\n"
        "\n"
        "def plain_tool(x: str) -> dict:\n"
        "    \"\"\"Echo x.\n"
        "\n"
        "    Args:\n"
        "        x: Input\n"
        "    \"\"\"\n"
        "    return {\"x\": x}\n");

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&registry));
    TEST_ASSERT_EQUAL_INT(0, registry_thread_safe(&registry, "plain_tool"));

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

void test_custom_tool_without_module_docstring_is_serial(void) {
    char home[] = "/tmp/custom_nodoc_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_cleanup();
    TEST_ASSERT_EQUAL_INT(0, app_home_init(home));

    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());

    char tool_path[600];
    snprintf(tool_path, sizeof(tool_path), "%s/tools/nodoc_tool.py", home);
    write_text_file(tool_path,
        "def nodoc_tool(x: str) -> dict:\n"
        "    \"\"\"Echo x.\n"
        "\n"
        "    Args:\n"
        "        x: Input\n"
        "    \"\"\"\n"
        "    return {\"x\": x}\n");

    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&registry));
    TEST_ASSERT_EQUAL_INT(0, registry_thread_safe(&registry, "nodoc_tool"));
    TEST_ASSERT_NULL(python_tool_get_match_arg("nodoc_tool"));

    python_cleanup_tool_files();
    app_home_cleanup();
    rmdir_recursive(home);
}

static char g_parallel_shell_args[128];

static void *run_shell_sleep(void *arg) {
    ToolCall call = { .id = "par-shell", .name = "shell",
                      .arguments = g_parallel_shell_args };
    ToolResult *result = (ToolResult *)arg;
    execute_python_file_tool_call(&call, result);
    return NULL;
}

void test_parallel_shell_batch_overlaps(void) {
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    char delay[64];
    TEST_ASSERT_EQUAL_INT(0, make_delay_script(1, delay, sizeof(delay)));
    snprintf(g_parallel_shell_args, sizeof(g_parallel_shell_args), "{\"command\": \"sh %s\"}", delay);

    enum { N = 3 };
    pthread_t threads[N];
    ToolResult results[N];
    memset(results, 0, sizeof(results));

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&threads[i], NULL, run_shell_sleep, &results[i]));
    }
    for (int i = 0; i < N; i++) pthread_join(threads[i], NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    double elapsed = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_INT(1, results[i].success);
        free(results[i].tool_call_id);
        free(results[i].result);
    }
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 2.2, "three 1s shell calls did not overlap");

    python_cleanup_tool_files();
    unlink(delay);
}

static int echo_tool_execute(const ToolCall *call, ToolResult *result) {
    result->tool_call_id = strdup(call->id);
    size_t n = strlen(call->arguments) + 16;
    result->result = malloc(n);
    snprintf(result->result, n, "{\"echo\": %s}", call->arguments);
    result->success = 1;
    return 0;
}

static int interrupt_tool_execute(const ToolCall *call, ToolResult *result) {
    interrupt_handler_trigger();
    return echo_tool_execute(call, result);
}

static void register_c_tool(ToolRegistry *reg, const char *name, tool_execute_func_t fn) {
    ToolFunction func = {0};
    func.name = strdup(name);
    func.description = strdup("Echo the arguments");
    func.execute_func = fn;
    ToolFunctionArray_push(&reg->functions, func);
}

static AgentSession script_session;

static void script_session_setup(void) {
    memset(&script_session, 0, sizeof(script_session));
    init_tool_registry(&script_session.tools);
    TEST_ASSERT_EQUAL_INT(0, python_init_tool_files());
    TEST_ASSERT_EQUAL_INT(0, python_load_tool_files());
    TEST_ASSERT_EQUAL_INT(0, register_python_tool(&script_session.tools));
    TEST_ASSERT_EQUAL_INT(0, python_register_tool_schemas(&script_session.tools));
    register_c_tool(&script_session.tools, "echo_c", echo_tool_execute);
    register_c_tool(&script_session.tools, "dev-radius_search", echo_tool_execute);
    register_c_tool(&script_session.tools, "interrupt_c", interrupt_tool_execute);
}

static void script_session_teardown(void) {
    cleanup_tool_registry(&script_session.tools);
    python_cleanup_tool_files();
}

/* Runs code through the python tool via the batch dispatch entry point and
 * returns the parsed python tool result; caller frees with cJSON_Delete. */
static cJSON *run_script(const char *code) {
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "code", code);
    char *args_json = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);

    ToolCall call = { .id = "script-test", .name = "python", .arguments = args_json };
    ToolResult result = {0};
    tool_batch_dispatch(&script_session, &call, &result);
    free(args_json);

    TEST_ASSERT_NOT_NULL(result.result);
    cJSON *parsed = cJSON_Parse(result.result);
    if (parsed == NULL || !result.success) {
        fprintf(stderr, "script result: %s\n", result.result);
    }
    free(result.tool_call_id);
    free(result.result);
    TEST_ASSERT_NOT_NULL(parsed);
    return parsed;
}

static const char *script_stdout(cJSON *parsed) {
    return cJSON_GetObjectItem(parsed, "stdout")->valuestring;
}

void test_script_calls_builtin_tool(void) {
    script_session_setup();
    cJSON *r = run_script("r = tools.echo_c(x=41)\nprint(r['echo']['x'] + 1)\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("42\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_maps_invalid_identifier_names(void) {
    script_session_setup();
    cJSON *r = run_script(
        "print(tools.dev_radius_search(q='a')['echo']['q'])\n"
        "print(tools.call('dev-radius_search', q='b')['echo']['q'])\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("a\nb\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_calls_python_file_tool(void) {
    script_session_setup();
    cJSON *r = run_script(
        "import tempfile\n"
        "tf = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "tf.write('alpha\\nbeta\\n')\n"
        "tf.close()\n"
        "r = tools.read_file(path=tf.name)\n"
        "print(r['total_lines'])\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("2\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_calls_file_tools_from_threads(void) {
    script_session_setup();
    cJSON *r = run_script(
        "import tempfile\n"
        "from concurrent.futures import ThreadPoolExecutor\n"
        "paths = []\n"
        "for i in range(4):\n"
        "    tf = tempfile.NamedTemporaryFile(mode='w', suffix='.txt', delete=False)\n"
        "    tf.write('x\\n' * (i + 1))\n"
        "    tf.close()\n"
        "    paths.append(tf.name)\n"
        "with ThreadPoolExecutor(4) as ex:\n"
        "    counts = list(ex.map(lambda p: tools.read_file(path=p)['total_lines'], paths))\n"
        "print(counts)\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("[1, 2, 3, 4]\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_unknown_tool_raises(void) {
    script_session_setup();
    cJSON *r = run_script(
        "try:\n"
        "    tools.no_such_tool(a=1)\n"
        "except ToolError as e:\n"
        "    print(e)\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_NOT_NULL(strstr(script_stdout(r), "Unknown tool: no_such_tool"));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_tool_failure_raises_with_result(void) {
    script_session_setup();
    cJSON *r = run_script(
        "try:\n"
        "    tools.read_file(path='/nonexistent/codemode.txt')\n"
        "except ToolError as e:\n"
        "    print(type(e.result).__name__, 'error' in e.result)\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("dict True\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_cannot_call_python_tool(void) {
    script_session_setup();
    cJSON *r = run_script(
        "try:\n"
        "    tools.python(code='print(1)')\n"
        "except ToolError as e:\n"
        "    print(e)\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_NOT_NULL(strstr(script_stdout(r), "cannot be called from a python script"));
    cJSON_Delete(r);
    script_session_teardown();
}

void test_script_lists_tools(void) {
    script_session_setup();
    cJSON *r = run_script(
        "names = {t['name']: t['description'] for t in tools.list()}\n"
        "print('echo_c' in names, 'read_file' in names, 'python' in names)\n"
        "print(names['echo_c'])\n");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("True True False\nEcho the arguments\n", script_stdout(r));
    cJSON_Delete(r);
    script_session_teardown();
}

/* The interrupt raised by a nested tool stops the script even though it
 * makes no further tool call. */
void test_script_stops_on_interrupt(void) {
    script_session_setup();
    cJSON *r = run_script(
        "print('first')\n"
        "tools.interrupt_c(n=1)\n"
        "while True:\n"
        "    pass\n");
    TEST_ASSERT_EQUAL_STRING("interrupted", cJSON_GetObjectItem(r, "error")->valuestring);
    TEST_ASSERT_EQUAL_STRING("Cancelled by user", cJSON_GetObjectItem(r, "message")->valuestring);
    TEST_ASSERT_EQUAL_STRING("first\n", script_stdout(r));
    cJSON_Delete(r);
    interrupt_clear();
    script_session_teardown();
}

void test_tools_unavailable_outside_tool_dispatch(void) {
    PythonExecutionParams params = {0};
    params.code = strdup(
        "try:\n"
        "    tools.echo_c()\n"
        "except ToolError as e:\n"
        "    print(e)\n");
    params.timeout_seconds = PYTHON_DEFAULT_TIMEOUT;
    PythonExecutionResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_python_code(&params, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.stdout_output, "only available inside a python tool call"));
    cleanup_python_params(&params);
    cleanup_python_result(&result);
}

int main(void) {
    // Initialize app home before Python interpreter (needed for tool files path)
    app_home_init(NULL);

    // Initialize interpreter once for all tests
    if (python_interpreter_init() != 0) {
        fprintf(stderr, "Failed to initialize Python interpreter\n");
        app_home_cleanup();
        return 1;
    }

    UNITY_BEGIN();

    RUN_TEST(test_python_interpreter_init_succeeds);
    RUN_TEST(test_python_tool_through_registry);
    RUN_TEST(test_python_execute_basic_code);
    RUN_TEST(test_python_sqlite3_module);
    RUN_TEST(test_python_state_persists);
    RUN_TEST(test_python_function_persists);
    RUN_TEST(test_python_exception_handling);
    RUN_TEST(test_python_state_after_exception);
    RUN_TEST(test_python_timeout);
    RUN_TEST(test_python_stdlib_json);
    RUN_TEST(test_python_stdlib_math);
    RUN_TEST(test_shell_tool_exit_code_propagates);
    RUN_TEST(test_shell_background_refused_without_repl);
    RUN_TEST(test_shell_background_returns_task_id);
    RUN_TEST(test_shell_rejects_foreground_sleep);
    RUN_TEST(test_shell_allows_sleep_as_argument);
    RUN_TEST(test_shell_allows_sleep_without_background_tasks);
    RUN_TEST(test_shell_reports_progress_lines);
    RUN_TEST(test_shell_progress_survives_nul_byte);
    RUN_TEST(test_shell_normalises_crlf_line_endings);
    RUN_TEST(test_shell_kill_tree_falls_back_on_killpg_error);
    RUN_TEST(test_shell_orphaned_reader_stops_after_join_timeout);
    RUN_TEST(test_shell_tool_cancel_kills_process_group);
    RUN_TEST(test_shell_cancel_kills_group_when_kill_is_interrupted);
    RUN_TEST(test_shell_tool_timeout_kills_process_group);
    RUN_TEST(test_shell_tool_ignores_cleared_flag);
    RUN_TEST(test_file_tool_keyboard_interrupt_without_cancel_is_failure);
    RUN_TEST(test_cancel_stops_pure_python_file_tool);
    RUN_TEST(test_cancel_stops_python_tool_script);
    RUN_TEST(test_second_press_stops_script_that_swallows_interrupt);
    RUN_TEST(test_python_tool_docstring_parsing);
    RUN_TEST(test_sys_module_accessible);
    RUN_TEST(test_pip_version_key_ordering);
    RUN_TEST(test_pip_find_best_wheel);
    RUN_TEST(test_pip_safe_extractall_rejects_traversal);
    RUN_TEST(test_pip_list_empty_site_packages);
    RUN_TEST(test_read_file_returns_dict);
    RUN_TEST(test_search_files_new_features);
    RUN_TEST(test_list_dir_iso_timestamps);
    RUN_TEST(test_apply_patch_basic);
    RUN_TEST(test_retired_default_tools_removed_only_when_unmodified);
    RUN_TEST(test_unmodified_old_default_is_refreshed);
    RUN_TEST(test_stale_default_without_manifest_is_refreshed);
    RUN_TEST(test_stale_default_missing_manifest_entry_is_refreshed);
    RUN_TEST(test_nonstring_manifest_entry_fails_closed);
    RUN_TEST(test_manifest_written_and_user_edits_preserved);
RUN_TEST(test_file_tool_runs_on_non_main_thread);
    RUN_TEST(test_concurrent_calls_isolate_results);
    RUN_TEST(test_concurrent_calls_isolate_exceptions);
    RUN_TEST(test_invoke_nested_json_literals);
    RUN_TEST(test_interpreter_restart_after_gil_release);
    RUN_TEST(test_default_tools_thread_safety);
    RUN_TEST(test_custom_tool_defaults_serial);
    RUN_TEST(test_custom_tool_without_module_docstring_is_serial);
    RUN_TEST(test_parallel_shell_batch_overlaps);
    RUN_TEST(test_script_calls_builtin_tool);
    RUN_TEST(test_script_maps_invalid_identifier_names);
    RUN_TEST(test_script_calls_python_file_tool);
    RUN_TEST(test_script_calls_file_tools_from_threads);
    RUN_TEST(test_script_unknown_tool_raises);
    RUN_TEST(test_script_tool_failure_raises_with_result);
    RUN_TEST(test_script_cannot_call_python_tool);
    RUN_TEST(test_script_lists_tools);
    RUN_TEST(test_script_stops_on_interrupt);
    RUN_TEST(test_tools_unavailable_outside_tool_dispatch);

    int result = UNITY_END();

    python_interpreter_shutdown();
    app_home_cleanup();

    return result;
}
