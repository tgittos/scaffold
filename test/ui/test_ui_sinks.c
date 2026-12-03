#include "unity.h"
#include "ui/tui/app/ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char out_path[] = "/tmp/ui_sinks_out_XXXXXX";
static char err_path[] = "/tmp/ui_sinks_err_XXXXXX";
static int saved_out = -1, saved_err = -1;

static void read_file(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r");
    size_t got = f ? fread(buf, 1, n - 1, f) : 0;
    buf[got] = '\0';
    if (f) fclose(f);
}

void setUp(void) {
    strcpy(out_path, "/tmp/ui_sinks_out_XXXXXX");
    strcpy(err_path, "/tmp/ui_sinks_err_XXXXXX");
    close(mkstemp(out_path));
    close(mkstemp(err_path));
    fflush(stdout);
    fflush(stderr);
    saved_out = dup(STDOUT_FILENO);
    saved_err = dup(STDERR_FILENO);
    freopen(out_path, "w", stdout);
    freopen(err_path, "w", stderr);
    setenv("TERM", "xterm-256color", 1);
    unsetenv("COLUMNS");
}

void tearDown(void) {
    ui_shutdown();
    fflush(stdout);
    fflush(stderr);
    dup2(saved_out, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);
    close(saved_out);
    close(saved_err);
    unlink(out_path);
    unlink(err_path);
}

static void run_turn(void) {
    ui_status_model("gpt-x", 1000);
    ui_turn_start(UI_TURN_USER, "hi");
    ui_text_delta("# H\nbo", 6);
    ui_text_delta("dy", 2);
    ui_round_end(100, 5);
    ui_turn_end(1, 0, 0, NULL);
    ui_flush();
    fflush(stdout);
    fflush(stderr);
}

static void test_plain_turn_text(void) {
    TEST_ASSERT_EQUAL(0, ui_init(UI_SINK_AUTO, 0, 0));
    TEST_ASSERT_EQUAL(UI_SINK_PLAIN, ui_sink());
    run_turn();
    char out[512], err[512];
    read_file(out_path, out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    TEST_ASSERT_EQUAL_STRING("H\n\nbody\n", out);
    TEST_ASSERT_NULL(strchr(out, '\x1b'));
    TEST_ASSERT_EQUAL_STRING("  \xe2\x94\x94 5 tokens   10.0%/1.0k  gpt-x\n", err);
}

static void test_notice_and_tools(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ui_notice(UI_WARN, "x %d", 1);
    ui_turn_start(UI_TURN_USER, "");
    ui_tool_start("1", "shell", "ls");
    ui_tool_end("1", "shell", 0, "denied");
    ui_turn_end(0, 1, 0, NULL);
    fflush(stdout);
    fflush(stderr);
    char out[512], err[512];
    read_file(out_path, out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    /* Warnings and errors are diagnostics: stderr, out of a redirected answer. */
    TEST_ASSERT_EQUAL_STRING("\xe2\x9c\x97 shell (ls)\n  \xe2\x94\x94\xe2\x94\x80 Error: denied\n", out);
    TEST_ASSERT_EQUAL_STRING("x 1\n\nCancelled - nothing saved to history.\n", err);
}

static void test_rounds_before_init_end_their_line(void) {
    ui_text_delta("Let me read it.", 15);
    ui_round_end(1, 1);
    ui_text_delta("It says X.", 10);
    ui_round_end(1, 1);
    fflush(stdout);
    char out[128];
    read_file(out_path, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Let me read it.\nIt says X.\n", out);
}

static void test_json_mode_keeps_stdout_clean(void) {
    ui_init(UI_SINK_AUTO, 1, 0);
    TEST_ASSERT_EQUAL(UI_SINK_PLAIN, ui_sink());
    run_turn();
    char out[512], err[512];
    read_file(out_path, out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_NOT_NULL(strstr(err, "body"));
}

static void test_calls_before_init_reach_stderr(void) {
    ui_notice(UI_ERROR, "early %d", 7);
    ui_text_delta("tx", 2);
    fflush(stdout);
    fflush(stderr);
    char out[128], err[128];
    read_file(out_path, out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    TEST_ASSERT_EQUAL_STRING("early 7\n", err);
    TEST_ASSERT_EQUAL_STRING("tx", out);
}

static void test_child_process_is_plain(void) {
    ui_init(UI_SINK_TTY, 0, 1);
    TEST_ASSERT_EQUAL(UI_SINK_PLAIN, ui_sink());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_plain_turn_text);
    RUN_TEST(test_notice_and_tools);
    RUN_TEST(test_rounds_before_init_end_their_line);
    RUN_TEST(test_json_mode_keeps_stdout_clean);
    RUN_TEST(test_child_process_is_plain);
    RUN_TEST(test_calls_before_init_reach_stderr);
    return UNITY_END();
}
