#include "unity.h"
#include "util/process_spawn.h"
#include "util/interrupt.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A job plus everything read from its output pipe so far. */
typedef struct {
    process_shell_job_t *job;
    char buf[8192];
    size_t len;
    int status;
    int done;
} job_run_t;

void setUp(void) { interrupt_clear(); }

void tearDown(void) { interrupt_clear(); }

/* Reads whatever the job's output pipe has right now, without blocking. */
static void read_output(job_run_t *r) {
    const int fd = process_shell_out_fd(r->job);
    if (fd < 0) return;
    char chunk[1024];
    for (;;) {
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n > 0) {
            size_t copy = (size_t)n;
            if (r->len + copy >= sizeof(r->buf)) copy = sizeof(r->buf) - 1 - r->len;
            if (copy > 0) memcpy(r->buf + r->len, chunk, copy);
            r->len += copy;
            r->buf[r->len] = '\0';
            continue;
        }
        if (n == 0) {
            process_shell_out_eof(r->job);
            return;
        }
        if (errno == EINTR) continue;
        /* EAGAIN, or a read error: nothing more right now. */
        return;
    }
}

/* Polls the job until it finishes or max_ms passes, collecting output. */
static int job_run_poll(job_run_t *r, int max_ms) {
    for (int waited = 0; waited < max_ms && !r->done; waited += 10) {
        read_output(r);
        r->done = process_shell_poll(r->job, &r->status);
        if (!r->done) usleep(10000);
    }
    read_output(r);
    return r->done;
}

static void start_job(job_run_t *r, const char *command, int timeout_sec) {
    memset(r, 0, sizeof(*r));
    TEST_ASSERT_EQUAL(0, process_shell_start(&r->job, command, "/tmp", timeout_sec));
    TEST_ASSERT_NOT_NULL(r->job);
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
    for (int i = 0; i < 100; i++) {
        if (process_gone(pid)) return 1;
        usleep(20000);
    }
    return 0;
}

void test_rejects_bad_arguments(void) {
    process_shell_job_t *job = NULL;
    TEST_ASSERT_EQUAL(-1, process_shell_start(NULL, "true", "/tmp", 10));
    TEST_ASSERT_EQUAL(-1, process_shell_start(&job, NULL, "/tmp", 10));
    TEST_ASSERT_EQUAL(-1, process_shell_start(&job, "true", NULL, 10));
    TEST_ASSERT_EQUAL(-1, process_shell_start(&job, "true", "/tmp", 0));
    TEST_ASSERT_NULL(job);
    TEST_ASSERT_EQUAL(-1, process_shell_out_fd(NULL));
    TEST_ASSERT_EQUAL(-1, process_shell_status_fd(NULL));
    TEST_ASSERT_EQUAL(-1, process_shell_pid(NULL));
    process_shell_out_eof(NULL);
    process_shell_destroy(NULL);
}

/* Output written before the command exits is readable while it still runs. */
void test_streams_output_before_exit(void) {
    job_run_t r = {0};
    start_job(&r, "printf one; sleep 0.4; printf two", 10);
    int saw_one_while_running = 0;
    for (int waited = 0; waited < 5000 && !r.done; waited += 50) {
        read_output(&r);
        if (strstr(r.buf, "one") != NULL && strstr(r.buf, "two") == NULL) saw_one_while_running = 1;
        r.done = process_shell_poll(r.job, &r.status);
        if (!r.done) usleep(50000);
    }
    read_output(&r);
    TEST_ASSERT_TRUE(r.done);
    TEST_ASSERT_EQUAL(0, r.status);
    TEST_ASSERT_TRUE(saw_one_while_running);
    TEST_ASSERT_EQUAL_STRING("onetwo", r.buf);
    process_shell_destroy(r.job);
}

void test_exit_code(void) {
    job_run_t r = {0};
    start_job(&r, "exit 7", 10);
    TEST_ASSERT_TRUE(job_run_poll(&r, 5000));
    TEST_ASSERT_EQUAL(7, r.status);
    process_shell_destroy(r.job);

    start_job(&r, "kill -9 $$", 10);
    TEST_ASSERT_TRUE(job_run_poll(&r, 5000));
    TEST_ASSERT_EQUAL(137, r.status);
    process_shell_destroy(r.job);
}

void test_failed_to_start(void) {
    job_run_t r = {0};
    memset(&r, 0, sizeof(r));
    TEST_ASSERT_EQUAL(0, process_shell_start(&r.job, "true", "/nonexistent-dir-xyz", 10));
    TEST_ASSERT_TRUE(job_run_poll(&r, 5000));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_FAILED_TO_START, r.status);
    /* Once finished the status stays put and the group is not signalled again. */
    int again = 0;
    TEST_ASSERT_EQUAL(1, process_shell_poll(r.job, &again));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_FAILED_TO_START, again);
    process_shell_destroy(r.job);
}

void test_timeout_kills_group(void) {
    job_run_t r = {0};
    const time_t start = time(NULL);
    start_job(&r, "echo $$; sleep 30 & echo $!; sleep 30", 1);
    TEST_ASSERT_TRUE(job_run_poll(&r, 4000));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_TIMED_OUT, r.status);
    TEST_ASSERT_TRUE(time(NULL) - start <= 3);

    int shell_pid = 0;
    int bg_pid = 0;
    TEST_ASSERT_EQUAL(2, sscanf(r.buf, "%d %d", &shell_pid, &bg_pid));
    /* The shell's pid is the job's pid; a background child's pid only comes
     * from the output. */
    TEST_ASSERT_EQUAL_INT((int)process_shell_pid(r.job), shell_pid);
    TEST_ASSERT_TRUE(bg_pid > 0);
    TEST_ASSERT_TRUE(wait_gone((pid_t)shell_pid));
    TEST_ASSERT_TRUE(wait_gone((pid_t)bg_pid));
    process_shell_destroy(r.job);
}

void test_cancel_kills_group(void) {
    job_run_t r = {0};
    start_job(&r, "echo $$; sleep 30", 30);
    for (int i = 0; i < 200 && strchr(r.buf, '\n') == NULL; i++) {
        read_output(&r);
        TEST_ASSERT_EQUAL(0, process_shell_poll(r.job, &r.status));
        if (strchr(r.buf, '\n') != NULL) break;
        usleep(10000);
    }
    TEST_ASSERT_NOT_NULL(strchr(r.buf, '\n'));
    const pid_t shell = process_shell_pid(r.job);
    int st = 0;
    TEST_ASSERT_EQUAL(1, process_shell_cancel(r.job, &st));
    TEST_ASSERT_EQUAL(PROCESS_CHECK_INTERRUPTED, st);
    TEST_ASSERT_TRUE(wait_gone(shell));

    /* Output written before the kill is still readable. */
    read_output(&r);
    int written_pid = 0;
    TEST_ASSERT_EQUAL(1, sscanf(r.buf, "%d", &written_pid));
    TEST_ASSERT_EQUAL_INT((int)shell, written_pid);
    process_shell_destroy(r.job);
}

/* A press that lands after the child exited reports the real exit code. */
void test_cancel_after_exit_reports_real_status(void) {
    job_run_t r = {0};
    start_job(&r, "true", 10);
    usleep(200000);
    int st = 12345;
    TEST_ASSERT_EQUAL(1, process_shell_cancel(r.job, &st));
    TEST_ASSERT_EQUAL(0, st);
    process_shell_destroy(r.job);
}

/* A command fast enough to exec, run and exit between the handshake read and
 * waitpid() still reports its real exit code, never FAILED_TO_START. The
 * first poll runs before the child has exec'd and the loop then polls without
 * sleeping, so some run lands in that window. */
void test_fast_command_never_reports_failed_start(void) {
    for (int run = 0; run < 40; run++) {
        process_shell_job_t *job = NULL;
        TEST_ASSERT_EQUAL(0, process_shell_start(&job, "true", "/tmp", 10));
        int st = -1;
        int done = 0;
        const time_t started = time(NULL);
        while (!done && time(NULL) - started <= 10) {
            done = process_shell_poll(job, &st);
        }
        TEST_ASSERT_TRUE_MESSAGE(done, "fast command never finished");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, st, "fast command misreported as failed to start");
        process_shell_destroy(job);
    }
}

/* A Ctrl+C landing on a just-started fast command reports its real exit code
 * or the cancel, never a failed start. */
void test_cancel_on_fresh_job_never_reports_failed_start(void) {
    for (int run = 0; run < 40; run++) {
        process_shell_job_t *job = NULL;
        TEST_ASSERT_EQUAL(0, process_shell_start(&job, "true", "/tmp", 10));
        int st = -1;
        TEST_ASSERT_EQUAL(1, process_shell_cancel(job, &st));
        TEST_ASSERT_TRUE_MESSAGE(st == 0 || st == PROCESS_CHECK_INTERRUPTED,
                                 "cancel misreported a fast command as failed to start");
        process_shell_destroy(job);
    }
}

/* Children the shell left behind are killed when the shell itself exits. */
void test_group_killed_when_shell_exits(void) {
    job_run_t r = {0};
    start_job(&r, "sleep 30 & echo $!", 30);
    TEST_ASSERT_TRUE(job_run_poll(&r, 5000));
    TEST_ASSERT_EQUAL(0, r.status);
    const pid_t bg = (pid_t)atoi(r.buf);
    TEST_ASSERT_TRUE(bg > 0);
    TEST_ASSERT_TRUE(wait_gone(bg));
    process_shell_destroy(r.job);
}

void test_out_eof_before_exit(void) {
    process_shell_job_t *job = NULL;
    /* Both merged fds must be closed: stdout and stderr share the pipe. */
    TEST_ASSERT_EQUAL(0, process_shell_start(&job, "exec >&- 2>&-; sleep 0.3", "/tmp", 10));
    int eof = 0;
    int done = 0;
    int status = 0;
    int still_running_after_eof = 0;
    for (int waited = 0; waited < 5000 && !done; waited += 10) {
        if (!eof) {
            const int fd = process_shell_out_fd(job);
            char c;
            const ssize_t n = read(fd, &c, 1);
            if (n == 0) {
                process_shell_out_eof(job);
                eof = 1;
                TEST_ASSERT_EQUAL(-1, process_shell_out_fd(job));
            }
        }
        done = process_shell_poll(job, &status);
        if (!done) {
            if (eof) still_running_after_eof = 1;
            usleep(10000);
        }
    }
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_EQUAL(0, status);
    TEST_ASSERT_TRUE(eof);
    TEST_ASSERT_TRUE(still_running_after_eof);
    process_shell_destroy(job);
}

void test_destroy_kills_running_job(void) {
    process_shell_job_t *job = NULL;
    TEST_ASSERT_EQUAL(0, process_shell_start(&job, "sleep 30", "/tmp", 30));
    const pid_t shell = process_shell_pid(job);
    TEST_ASSERT_TRUE(shell > 0);
    process_shell_destroy(job);
    TEST_ASSERT_TRUE(wait_gone(shell));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_rejects_bad_arguments);
    RUN_TEST(test_streams_output_before_exit);
    RUN_TEST(test_exit_code);
    RUN_TEST(test_failed_to_start);
    RUN_TEST(test_timeout_kills_group);
    RUN_TEST(test_cancel_kills_group);
    RUN_TEST(test_cancel_after_exit_reports_real_status);
    RUN_TEST(test_fast_command_never_reports_failed_start);
    RUN_TEST(test_cancel_on_fresh_job_never_reports_failed_start);
    RUN_TEST(test_group_killed_when_shell_exits);
    RUN_TEST(test_out_eof_before_exit);
    RUN_TEST(test_destroy_kills_running_job);
    return UNITY_END();
}
