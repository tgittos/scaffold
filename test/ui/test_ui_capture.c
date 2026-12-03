#include "unity.h"
#include "ui/tui/app/ui.h"
#include "ui/terminal_width.h"
#include "util/app_home.h"
#include "util/config.h"

#include <fcntl.h>
#include <pthread.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char out_path[] = "/tmp/ui_capture_out_XXXXXX";
static char err_path[] = "/tmp/ui_capture_err_XXXXXX";
static int saved_out = -1, saved_err = -1;

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return strdup("");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\0';
    fclose(f);
    return buf;
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void setUp(void) {
    strcpy(out_path, "/tmp/ui_capture_out_XXXXXX");
    strcpy(err_path, "/tmp/ui_capture_err_XXXXXX");
    close(mkstemp(out_path));
    close(mkstemp(err_path));
    saved_out = dup(STDOUT_FILENO);
    saved_err = dup(STDERR_FILENO);
    int o = open(out_path, O_WRONLY | O_TRUNC);
    int e = open(err_path, O_WRONLY | O_TRUNC);
    dup2(o, STDOUT_FILENO);
    dup2(e, STDERR_FILENO);
    close(o);
    close(e);
}

void tearDown(void) {
    ui_capture_stop();
    ui_shutdown();
    dup2(saved_out, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);
    close(saved_out);
    close(saved_err);
    unlink(out_path);
    unlink(err_path);
}

static void test_stray_stderr_line_becomes_one_print(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    TEST_ASSERT_EQUAL(0, ui_capture_start());
    TEST_ASSERT_EQUAL(5, write(STDERR_FILENO, "boom\n", 5));
    ui_capture_stop();
    char *err = read_file(err_path);
    char *out = read_file(out_path);
    TEST_ASSERT_EQUAL_STRING("boom\n", err);
    TEST_ASSERT_EQUAL_STRING("", out);
    free(err);
    free(out);
}

static void test_partial_line_flushes_after_silence(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    TEST_ASSERT_EQUAL(0, ui_capture_start());
    TEST_ASSERT_EQUAL(4, write(STDOUT_FILENO, "part", 4));
    usleep(400 * 1000);
    char *out = read_file(out_path);
    TEST_ASSERT_EQUAL_STRING("part\n", out);
    free(out);
}

static void test_stop_restores_fds(void) {
    struct stat before, during, after;
    fstat(STDERR_FILENO, &before);
    ui_init(UI_SINK_PLAIN, 0, 0);
    TEST_ASSERT_EQUAL(0, ui_capture_start());
    fstat(STDERR_FILENO, &during);
    TEST_ASSERT_FALSE(during.st_ino == before.st_ino && during.st_dev == before.st_dev);
    ui_capture_stop();
    fstat(STDERR_FILENO, &after);
    TEST_ASSERT_EQUAL(before.st_dev, after.st_dev);
    TEST_ASSERT_EQUAL(before.st_ino, after.st_ino);
}

#define FLOOD_LINES 116509 /* 9-byte lines: just over 1 MB */

static void *flood_stderr(void *arg) {
    (void)arg;
    char line[16];
    for (int i = 0; i < FLOOD_LINES; i++) {
        snprintf(line, sizeof(line), "x%07d\n", i);
        if (write(STDERR_FILENO, line, 9) != 9) break;
    }
    return NULL;
}

/* A tool flooding stderr while a turn streams must not deadlock the UI. */
static void test_flood_while_streaming(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    TEST_ASSERT_EQUAL(0, ui_capture_start());
    const int64_t start = now_ms();
    pthread_t t;
    pthread_create(&t, NULL, flood_stderr, NULL);
    ui_turn_start(UI_TURN_USER, "hi");
    for (int i = 0; i < 1000; i++) ui_text_delta("t ", 2);
    ui_round_end(1, 1);
    ui_turn_end(1, 0, 0, NULL);
    pthread_join(t, NULL);
    ui_capture_stop();
    TEST_ASSERT_LESS_THAN(5000, now_ms() - start);

    char *err = read_file(err_path);
    int next = 0;
    for (char *p = err; (p = strchr(p, 'x')) != NULL; p++) {
        TEST_ASSERT_EQUAL(next, atoi(p + 1));
        next++;
    }
    TEST_ASSERT_EQUAL(FLOOD_LINES, next);
    free(err);
}

/* The terminal sink captures fd 1, but width queries still see the terminal. */
static void test_tty_capture_keeps_terminal_width(void) {
    int master, slave;
    struct winsize ws = {.ws_row = 24, .ws_col = 132};
    TEST_ASSERT_EQUAL(0, openpty(&master, &slave, NULL, NULL, &ws));
    dup2(slave, STDOUT_FILENO);
    close(slave);
    const int rc = ui_init(UI_SINK_TTY, 0, 0);
    const UiSinkKind kind = ui_sink();
    const int cols = terminal_columns();
    ui_shutdown();
    dup2(saved_out, STDOUT_FILENO);
    close(master);
    TEST_ASSERT_EQUAL(0, rc);
    TEST_ASSERT_EQUAL(UI_SINK_TTY, kind);
    TEST_ASSERT_EQUAL(132, cols);
}

/* A crash while capture runs still gets its last words to the real stderr. */
static void test_abort_reaches_original_stderr(void) {
    fflush(NULL);
    dup2(saved_out, STDOUT_FILENO);
    const pid_t pid = fork();
    if (pid == 0) {
        struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        ui_init(UI_SINK_PLAIN, 0, 0);
        ui_capture_start();
        (void)!write(STDERR_FILENO, "FATAL-DIAG", 10);
        abort();
    }
    int status = 0;
    waitpid(pid, &status, 0);
    TEST_ASSERT_TRUE(WIFSIGNALED(status));
    TEST_ASSERT_EQUAL(SIGABRT, WTERMSIG(status));
    char *err = read_file(err_path);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "FATAL-DIAG"), err);
    TEST_ASSERT_NULL_MESSAGE(strstr(err, "x0"), "replayed stderr from an earlier capture");
    free(err);
}

/* A theme warning raised while the terminal sink opens reaches stderr
 * instead of re-entering the UI. */
static void test_tty_init_with_bad_theme_warns(void) {
    char home[] = "/tmp/ui_capture_home_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_init(home);
    config_init();
    char cfg[128];
    snprintf(cfg, sizeof(cfg), "%s/cfg.json", home);
    FILE *f = fopen(cfg, "w");
    fputs("{\"theme\":\"nope\"}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file(cfg));

    int master, slave;
    struct winsize ws = {.ws_row = 24, .ws_col = 80};
    TEST_ASSERT_EQUAL(0, openpty(&master, &slave, NULL, NULL, &ws));
    dup2(slave, STDOUT_FILENO);
    close(slave);
    alarm(5);
    const int rc = ui_init(UI_SINK_TTY, 0, 0);
    alarm(0);
    ui_shutdown();
    dup2(saved_out, STDOUT_FILENO);
    close(master);
    config_cleanup();
    unlink(cfg);
    rmdir(home);

    TEST_ASSERT_EQUAL(0, rc);
    char *err = read_file(err_path);
    TEST_ASSERT_NOT_NULL(strstr(err, "Theme nope: cannot read themes/nope.json; using default"));
    free(err);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_stray_stderr_line_becomes_one_print);
    RUN_TEST(test_partial_line_flushes_after_silence);
    RUN_TEST(test_stop_restores_fds);
    RUN_TEST(test_flood_while_streaming);
    RUN_TEST(test_tty_capture_keeps_terminal_width);
    RUN_TEST(test_abort_reaches_original_stderr);
    RUN_TEST(test_tty_init_with_bad_theme_warns);
    return UNITY_END();
}
