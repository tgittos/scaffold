#include "unity.h"
#include "ui/tui/app/ui.h"
#include "util/ansi_codes.h"
#include "ui/output_formatter.h"
#include "ui/spinner.h"

#include <pthread.h>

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

static void test_printf_joins_partial_lines(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ui_printf(UI_OUT, "a");
    ui_printf(UI_OUT, "b\n");
    ui_printf(UI_OUT, "c");
    ui_print_flush(UI_OUT);
    ui_printf(UI_ERR, "e%d\n", 1);
    fflush(stdout);
    fflush(stderr);
    char out[256], err[256];
    read_file(out_path, out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    TEST_ASSERT_EQUAL_STRING("ab\nc\n", out);
    TEST_ASSERT_EQUAL_STRING("e1\n", err);
}

static void test_printf_strips_sgr_in_plain(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ui_printf(UI_OUT, TERM_RED "x" TERM_RESET "\n");
    fflush(stdout);
    char out[256];
    read_file(out_path, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("x\n", out);
}

static void *print_lines(void *arg) {
    const int id = *(int *)arg;
    for (int i = 0; i < 1000; i++) {
        ui_printf(UI_OUT, "t%d-", id);
        ui_printf(UI_OUT, "%d\n", i);
    }
    return NULL;
}

static void test_printf_threads_never_interleave(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    pthread_t a, b;
    int ia = 1, ib = 2;
    pthread_create(&a, NULL, print_lines, &ia);
    pthread_create(&b, NULL, print_lines, &ib);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    fflush(stdout);
    static char out[64 * 1024];
    read_file(out_path, out, sizeof(out));
    int next[3] = {0, 0, 0}, lines = 0;
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        int id = 0, i = 0;
        TEST_ASSERT_EQUAL_MESSAGE(2, sscanf(line, "t%d-%d", &id, &i), line);
        TEST_ASSERT_TRUE(id == 1 || id == 2);
        TEST_ASSERT_EQUAL(next[id], i);
        next[id]++;
        lines++;
    }
    TEST_ASSERT_EQUAL(2000, lines);
}

static void *print_partial(void *arg) {
    (void)arg;
    ui_printf(UI_OUT, "done");
    return NULL;
}

static void test_printf_before_init_writes_through(void) {
    ui_printf(UI_OUT, "Enter code: ");
    ui_print_flush(UI_OUT);
    fflush(stdout);
    char out[64];
    read_file(out_path, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Enter code: ", out);
}

static void test_thread_exit_flushes_partial_line(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    pthread_t t;
    pthread_create(&t, NULL, print_partial, NULL);
    pthread_join(t, NULL);
    fflush(stdout);
    char out[64];
    read_file(out_path, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("done\n", out);
}

static void read_out(char *buf, size_t n) {
    ui_flush();
    fflush(stdout);
    read_file(out_path, buf, n);
}

static void assert_single_blank_lines(const char *out) {
    TEST_ASSERT_NULL_MESSAGE(strstr(out, "\n\n\n"), out);
}

static void test_display_thinking_then_answer(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    display_streaming_thinking("hmm", 3);
    display_streaming_text("answer", 6);
    display_streaming_complete(1, 1);
    char out[256];
    read_out(out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("hmm\n\nanswer\n", out);
}

static void test_display_answer_tool_answer(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ui_turn_start(UI_TURN_USER, NULL);
    display_streaming_text("a", 1);
    display_streaming_complete(1, 1);
    spinner_start("1", "read_file", "{\"path\":\"x.txt\"}");
    spinner_stop("1");
    display_streaming_tool_result("1", "read_file", "{\"path\":\"x.txt\"}", "ok", 1);
    display_streaming_text("b", 1);
    display_streaming_complete(1, 1);
    ui_turn_end(1, 0, 0, NULL);
    char out[256];
    read_out(out, sizeof(out));
    assert_single_blank_lines(out);
    TEST_ASSERT_EQUAL_STRING_LEN("a\n\n\xe2\x9c\x93 read_file", out, 13);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, ")\n\nb\n"), out);
    TEST_ASSERT_NULL(strchr(out, '\x1b'));
}

static void test_display_notification_mid_stream(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    display_streaming_text("x\n\n", 3);
    display_message_notification(1);
    display_streaming_text("y", 1);
    display_streaming_complete(1, 1);
    char out[256], err[256];
    read_out(out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    /* The notice is a warning, so it sits on stderr, apart from the answer. */
    TEST_ASSERT_EQUAL_STRING("x\n\ny\n", out);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "1 new message\n"), err);
}

static void test_display_cancel(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ui_turn_start(UI_TURN_USER, NULL);
    display_streaming_text("part", 4);
    display_cancellation_message(0, 1, false);
    ui_turn_end(0, 1, 0, NULL);
    char out[256], err[256];
    read_out(out, sizeof(out));
    read_file(err_path, err, sizeof(err));
    TEST_ASSERT_EQUAL_STRING("part\n", out);
    TEST_ASSERT_EQUAL_STRING("Cancelled - nothing saved to history.\n", err);
}

static void test_buffered_response_renders_markdown(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    ParsedResponse r = {0};
    r.thinking_content = "considering";
    r.response_content = "Some **bold** text";
    r.prompt_tokens = 3;
    r.completion_tokens = 2;
    print_formatted_response_improved(&r);
    char out[256];
    read_out(out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("considering\n\nSome bold text\n", out);
}

static void ignore_choice(const char *value, void *ctx) {
    (void)value;
    (void)ctx;
}

static void test_choose_needs_terminal(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    const UiChoice choices[] = {{"a", "a", NULL}};
    TEST_ASSERT_EQUAL(-1, ui_choose("Pick", choices, 1, "a", ignore_choice, NULL));
}

static void test_table_plain(void) {
    ui_init(UI_SINK_PLAIN, 0, 0);
    const char *headers[] = {"ID", "Name"};
    const char *cells[] = {"1", "alpha", "2", "beta"};
    ui_table(headers, 2, cells, 2);
    ui_flush();
    fflush(stdout);
    char out[1024];
    read_file(out_path, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("┌────┬───────┐\n│ ID │ Name  │\n├────┼───────┤\n│ 1  │ alpha │\n│ 2  │ beta  │\n└────┴───────┘\n", out);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_table_plain);
    RUN_TEST(test_choose_needs_terminal);
    RUN_TEST(test_display_thinking_then_answer);
    RUN_TEST(test_display_answer_tool_answer);
    RUN_TEST(test_display_notification_mid_stream);
    RUN_TEST(test_display_cancel);
    RUN_TEST(test_buffered_response_renders_markdown);
    RUN_TEST(test_plain_turn_text);
    RUN_TEST(test_notice_and_tools);
    RUN_TEST(test_rounds_before_init_end_their_line);
    RUN_TEST(test_json_mode_keeps_stdout_clean);
    RUN_TEST(test_child_process_is_plain);
    RUN_TEST(test_calls_before_init_reach_stderr);
    RUN_TEST(test_printf_joins_partial_lines);
    RUN_TEST(test_printf_strips_sgr_in_plain);
    RUN_TEST(test_printf_threads_never_interleave);
    RUN_TEST(test_thread_exit_flushes_partial_line);
    RUN_TEST(test_printf_before_init_writes_through);
    return UNITY_END();
}
