#include "unity.h"
#include "util/process_spawn.h"
#include "util/interrupt.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define BUF_SIZE 4096

static char buf[BUF_SIZE];
static int status;
static int truncated;

void setUp(void) {
    memset(buf, 'x', sizeof(buf));
    status = 12345;
    truncated = 12345;
    interrupt_clear();
}

void tearDown(void) {
    interrupt_clear();
}

static int run(const char *cmd, int timeout_sec) {
    return process_spawn_shell_capture(cmd, "/tmp", timeout_sec, &status, buf, sizeof(buf), &truncated);
}

/* A killed process may linger as a zombie when no init reaps orphans. */
static int process_gone(pid_t pid) {
    if (kill(pid, 0) != 0 && errno == ESRCH) return 1;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (f == NULL) return 0;
    char state = 0;
    int matched = fscanf(f, "%*d %*s %c", &state);
    fclose(f);
    return matched == 1 && state == 'Z';
}

static int wait_gone(pid_t pid) {
    for (int i = 0; i < 50; i++) {
        if (process_gone(pid)) return 1;
        usleep(20000);
    }
    return 0;
}

void test_exit_zero_passes(void) {
    TEST_ASSERT_EQUAL(0, run("true", 10));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("", buf);
    TEST_ASSERT_EQUAL(0, truncated);
}

void test_exit_codes_are_reported(void) {
    TEST_ASSERT_EQUAL(0, run("false", 10));
    TEST_ASSERT_EQUAL(1, status);
    TEST_ASSERT_EQUAL(0, run("exit 3", 10));
    TEST_ASSERT_EQUAL(3, status);
}

void test_nonexistent_command_fails(void) {
    TEST_ASSERT_EQUAL(0, run("/nonexistent/scaffold-capture-command", 10));
    TEST_ASSERT_EQUAL(127, status);
}

void test_missing_cwd_fails_to_start(void) {
    TEST_ASSERT_EQUAL(0, process_spawn_shell_capture("true", "/nonexistent/scaffold-dir", 10,
                                                      &status, buf, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_FAILED_TO_START, status);
}

void test_rejects_bad_arguments(void) {
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture(NULL, "/tmp", 10, &status, buf, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture("true", NULL, 10, &status, buf, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture("true", "/tmp", 0, &status, buf, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture("true", "/tmp", 10, NULL, buf, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture("true", "/tmp", 10, &status, NULL, sizeof(buf), &truncated));
    TEST_ASSERT_EQUAL(-1, process_spawn_shell_capture("true", "/tmp", 10, &status, buf, 0, &truncated));
}

void test_runs_in_cwd(void) {
    TEST_ASSERT_EQUAL(0, run("pwd", 10));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_NOT_NULL(strstr(buf, "/tmp"));
}

void test_captures_stdout_and_stderr(void) {
    TEST_ASSERT_EQUAL(0, run("echo out; echo err >&2", 10));
    TEST_ASSERT_NOT_NULL(strstr(buf, "out"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "err"));
}

void test_keeps_head_and_marks_truncation(void) {
    char small[16];
    TEST_ASSERT_EQUAL(0, process_spawn_shell_capture(
        "head -c 20000 /dev/zero | tr '\\0' a; printf END", "/tmp", 10,
        &status, small, sizeof(small), &truncated));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("aaaaaaaaaaaaaaa", small);
    TEST_ASSERT_EQUAL(1, truncated);
}

void test_no_truncation_flag_for_small_output(void) {
    TEST_ASSERT_EQUAL(0, run("echo hi", 10));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("hi\n", buf);
    TEST_ASSERT_EQUAL(0, truncated);
}

void test_null_truncated_pointer_accepted(void) {
    TEST_ASSERT_EQUAL(0, process_spawn_shell_capture("echo hi", "/tmp", 10, &status, buf, sizeof(buf), NULL));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("hi\n", buf);
}

void test_timeout_is_reported(void) {
    TEST_ASSERT_EQUAL(0, run("sleep 30", 1));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_TIMED_OUT, status);
}

void test_timeout_kills_process_group(void) {
    TEST_ASSERT_EQUAL(0, run("sleep 100 & echo $!; wait", 1));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_TIMED_OUT, status);
    pid_t bg = (pid_t)atoi(buf);
    TEST_ASSERT_TRUE(bg > 0);
    TEST_ASSERT_TRUE(wait_gone(bg));
}

static void raise_interrupt(int sig) {
    (void)sig;
    interrupt_handler_trigger();
}

void test_interrupt_ends_capture_and_kills_group(void) {
    signal(SIGALRM, raise_interrupt);
    struct itimerval timer = { .it_value = { .tv_sec = 0, .tv_usec = 500000 } };
    TEST_ASSERT_EQUAL(0, setitimer(ITIMER_REAL, &timer, NULL));

    time_t start = time(NULL);
    TEST_ASSERT_EQUAL(0, run("sleep 100 & echo $!; wait", 60));
    signal(SIGALRM, SIG_DFL);
    TEST_ASSERT_EQUAL(PROCESS_CHECK_INTERRUPTED, status);
    TEST_ASSERT_TRUE(time(NULL) - start < 60);
    pid_t bg = (pid_t)atoi(buf);
    TEST_ASSERT_TRUE(bg > 0);
    TEST_ASSERT_TRUE(wait_gone(bg));
}

void test_strips_embedded_python_environment(void) {
    setenv("PYTHONHOME", "/zip", 1);
    setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
    TEST_ASSERT_EQUAL(0, run("test -z \"$PYTHONHOME\" && test -z \"$PYTHONDONTWRITEBYTECODE\"", 10));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("/zip", getenv("PYTHONHOME"));
    unsetenv("PYTHONHOME");
    unsetenv("PYTHONDONTWRITEBYTECODE");
}

void test_stdin_is_dev_null(void) {
    TEST_ASSERT_EQUAL(0, run("cat", 10));
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_EQUAL_STRING("", buf);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_exit_zero_passes);
    RUN_TEST(test_exit_codes_are_reported);
    RUN_TEST(test_nonexistent_command_fails);
    RUN_TEST(test_missing_cwd_fails_to_start);
    RUN_TEST(test_rejects_bad_arguments);
    RUN_TEST(test_runs_in_cwd);
    RUN_TEST(test_captures_stdout_and_stderr);
    RUN_TEST(test_keeps_head_and_marks_truncation);
    RUN_TEST(test_no_truncation_flag_for_small_output);
    RUN_TEST(test_null_truncated_pointer_accepted);
    RUN_TEST(test_timeout_is_reported);
    RUN_TEST(test_timeout_kills_process_group);
    RUN_TEST(test_interrupt_ends_capture_and_kills_group);
    RUN_TEST(test_strips_embedded_python_environment);
    RUN_TEST(test_stdin_is_dev_null);
    return UNITY_END();
}
