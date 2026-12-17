#include "../../test/unity/unity.h"
#include "ui/slash_commands.h"
#include "agent/session.h"
#include "session/conversation_tracker.h"
#include "session/rolling_summary.h"
#include <stdlib.h>
#include <stdbool.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Track which handler was called and with what args */
static int g_handler_called;
static char g_handler_args[256];
static AgentSession *g_handler_session;

static void reset_tracking(void) {
    g_handler_called = 0;
    g_handler_args[0] = '\0';
    g_handler_session = NULL;
}

static int mock_handler_a(const char *args, AgentSession *session) {
    g_handler_called = 1;
    snprintf(g_handler_args, sizeof(g_handler_args), "%s", args);
    g_handler_session = session;
    return 0;
}

static int mock_handler_b(const char *args, AgentSession *session) {
    g_handler_called = 2;
    snprintf(g_handler_args, sizeof(g_handler_args), "%s", args);
    g_handler_session = session;
    return 0;
}

static int mock_handler_returns_error(const char *args, AgentSession *session) {
    (void)args; (void)session;
    g_handler_called = 99;
    return -1;
}

void setUp(void) {
    slash_commands_cleanup();
    reset_tracking();
}

void tearDown(void) {
    slash_commands_cleanup();
    conversation_tracker_set_session_id(NULL);
}

void test_register_and_dispatch(void) {
    TEST_ASSERT_EQUAL_INT(0, slash_command_register("foo", "desc", mock_handler_a));
    TEST_ASSERT_EQUAL_INT(0, slash_command_dispatch("/foo", NULL));
    TEST_ASSERT_EQUAL_INT(1, g_handler_called);
    TEST_ASSERT_EQUAL_STRING("", g_handler_args);
}

void test_dispatch_with_args(void) {
    slash_command_register("bar", "desc", mock_handler_a);
    slash_command_dispatch("/bar hello world", NULL);
    TEST_ASSERT_EQUAL_INT(1, g_handler_called);
    TEST_ASSERT_EQUAL_STRING("hello world", g_handler_args);
}

void test_dispatch_strips_leading_spaces(void) {
    slash_command_register("cmd", "desc", mock_handler_a);
    slash_command_dispatch("/cmd   spaced", NULL);
    TEST_ASSERT_EQUAL_STRING("spaced", g_handler_args);
}

void test_dispatch_unknown_command(void) {
    slash_command_register("known", "desc", mock_handler_a);
    TEST_ASSERT_EQUAL_INT(SLASH_NOT_FOUND, slash_command_dispatch("/unknown", NULL));
    TEST_ASSERT_EQUAL_INT(0, g_handler_called);
}

void test_handler_error_not_forwarded(void) {
    /* Lines starting with '/' are never forwarded to the LLM,
     * regardless of dispatch result. */
    TEST_ASSERT_FALSE(repl_should_forward_to_llm("/memory bad"));
    TEST_ASSERT_FALSE(repl_should_forward_to_llm("/unknown"));
    TEST_ASSERT_TRUE(repl_should_forward_to_llm("hello world"));
    TEST_ASSERT_FALSE(repl_should_forward_to_llm(NULL));
}

void test_dispatch_null_line(void) {
    TEST_ASSERT_EQUAL_INT(-1, slash_command_dispatch(NULL, NULL));
}

void test_dispatch_no_slash_prefix(void) {
    slash_command_register("cmd", "desc", mock_handler_a);
    TEST_ASSERT_EQUAL_INT(-1, slash_command_dispatch("cmd", NULL));
    TEST_ASSERT_EQUAL_INT(0, g_handler_called);
}

void test_dispatch_correct_handler(void) {
    slash_command_register("alpha", "desc", mock_handler_a);
    slash_command_register("beta", "desc", mock_handler_b);

    slash_command_dispatch("/beta arg", NULL);
    TEST_ASSERT_EQUAL_INT(2, g_handler_called);
    TEST_ASSERT_EQUAL_STRING("arg", g_handler_args);
}

void test_dispatch_prefix_not_matched(void) {
    slash_command_register("foo", "desc", mock_handler_a);
    /* "/foobar" should NOT match "/foo" — requires word boundary */
    TEST_ASSERT_EQUAL_INT(SLASH_NOT_FOUND, slash_command_dispatch("/foobar", NULL));
    TEST_ASSERT_EQUAL_INT(0, g_handler_called);
}

void test_dispatch_passes_session(void) {
    /* Use an opaque non-NULL pointer — we only verify it's passed through */
    int sentinel;
    AgentSession *fake_session = (AgentSession *)&sentinel;

    slash_command_register("cmd", "desc", mock_handler_a);
    slash_command_dispatch("/cmd", fake_session);
    TEST_ASSERT_EQUAL_PTR(fake_session, g_handler_session);
}

void test_dispatch_returns_handler_result(void) {
    slash_command_register("fail", "desc", mock_handler_returns_error);
    TEST_ASSERT_EQUAL_INT(-1, slash_command_dispatch("/fail", NULL));
    TEST_ASSERT_EQUAL_INT(99, g_handler_called);
}

void test_register_overflow(void) {
    /* Fill to capacity */
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_INT(0, slash_command_register("x", "desc", mock_handler_a));
    }
    /* 17th should fail */
    TEST_ASSERT_EQUAL_INT(-1, slash_command_register("overflow", "desc", mock_handler_a));
}

void test_cleanup_resets(void) {
    slash_command_register("cmd", "desc", mock_handler_a);
    TEST_ASSERT_EQUAL_INT(0, slash_command_dispatch("/cmd", NULL));

    slash_commands_cleanup();
    TEST_ASSERT_EQUAL_INT(SLASH_NOT_FOUND, slash_command_dispatch("/cmd", NULL));
}

void test_empty_registry(void) {
    TEST_ASSERT_EQUAL_INT(SLASH_NOT_FOUND, slash_command_dispatch("/anything", NULL));
}

/* Unknown command with args: error must name only the command token, not the args */
void test_unknown_command_message_first_token_only(void) {
    /* Redirect stderr to a temp file to capture the error message */
    char path[] = "/tmp/test_slash_stderr.XXXXXX";
    int fd = mkstemp(path);
    TEST_ASSERT_TRUE(fd >= 0);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);

    slash_command_dispatch("/foo bar baz", NULL);

    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);

    FILE *in = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(in);
    char captured[512] = {0};
    size_t n = fread(captured, 1, sizeof(captured) - 1, in);
    captured[n] = '\0';
    fclose(in);
    remove(path);

    TEST_ASSERT_NOT_NULL(strstr(captured, "/foo"));
    TEST_ASSERT_NULL(strstr(captured, "bar"));
    TEST_ASSERT_NULL(strstr(captured, "baz"));
}

void test_turn_commands(void) {
    slash_commands_init(NULL);
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/recap"));
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/recap 5"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_is_turn("/help"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_is_turn("/recapx"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_is_turn("hello"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_register_turn("t", "turn", mock_handler_a));
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/t"));
}

static AgentSession g_session;

static AgentSession *make_session(void) {
    memset(&g_session, 0, sizeof(g_session));
    snprintf(g_session.session_id, sizeof(g_session.session_id), "agent-id");
    init_conversation_history(&g_session.session_data.conversation);
    rolling_summary_init(&g_session.session_data.rolling_summary);
    return &g_session;
}

static void seed_session(AgentSession *session) {
    append_conversation_message(&session->session_data.conversation, "user", "hi");
    append_conversation_message(&session->session_data.conversation, "assistant", "hello");
    session->session_data.rolling_summary.summary_text = strdup("summary");
    session->first_turn_context_injected = 1;
    conversation_tracker_set_session_id("before");
}

static void free_session(AgentSession *session) {
    cleanup_conversation_history(&session->session_data.conversation);
    rolling_summary_cleanup(&session->session_data.rolling_summary);
}

void test_clear_and_new_are_turn_commands(void) {
    slash_commands_init(NULL);
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/clear"));
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/new"));
}

void test_clear_resets_session(void) {
    slash_commands_init(NULL);
    AgentSession *session = make_session();
    seed_session(session);

    TEST_ASSERT_EQUAL_INT(0, slash_command_run_turn(session, "/clear"));

    const char *id = conversation_tracker_session_id();
    TEST_ASSERT_NOT_NULL(id);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(id, "before"));
    TEST_ASSERT_EQUAL_size_t(0, session->session_data.conversation.count);
    TEST_ASSERT_NULL(session->session_data.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_INT(0, session->first_turn_context_injected);
    TEST_ASSERT_EQUAL_STRING("agent-id", session->session_id);
    free_session(session);
}

void test_clear_empty_session_reports_zero(void) {
    slash_commands_init(NULL);
    AgentSession *session = make_session();

    char path[] = "/tmp/test_slash_stdout.XXXXXX";
    int fd = mkstemp(path);
    TEST_ASSERT_TRUE(fd >= 0);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    dup2(fd, STDOUT_FILENO);
    close(fd);

    int rc = slash_command_run_turn(session, "/clear");

    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);

    FILE *in = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(in);
    char captured[512] = {0};
    size_t n = fread(captured, 1, sizeof(captured) - 1, in);
    captured[n] = '\0';
    fclose(in);
    remove(path);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL(strstr(captured, "dropped 0 messages"));
    free_session(session);
}

void test_new_is_alias_for_clear(void) {
    slash_commands_init(NULL);
    AgentSession *session = make_session();
    seed_session(session);

    TEST_ASSERT_EQUAL_INT(0, slash_command_run_turn(session, "/new"));

    TEST_ASSERT_NOT_EQUAL(0, strcmp(conversation_tracker_session_id(), "before"));
    TEST_ASSERT_EQUAL_size_t(0, session->session_data.conversation.count);
    free_session(session);
}

static void run_captured(AgentSession *session, const char *line, int *rc,
                         char *out, size_t out_size) {
    char path[] = "/tmp/test_slash_stdout.XXXXXX";
    int fd = mkstemp(path);
    TEST_ASSERT_TRUE(fd >= 0);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    dup2(fd, STDOUT_FILENO);
    close(fd);

    *rc = slash_command_run_turn(session, (void *)line);

    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);

    FILE *in = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(out, 1, out_size - 1, in);
    out[n] = '\0';
    fclose(in);
    remove(path);
}

void test_compact_is_turn_command(void) {
    slash_commands_init(NULL);
    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/compact"));
}

void test_compact_keeps_conversation_when_summary_fails(void) {
    slash_commands_init(NULL);
    AgentSession *session = make_session();
    for (int i = 0; i < 20; i++) {
        append_conversation_message(&session->session_data.conversation,
                                    i % 2 ? "assistant" : "user",
                                    "0123456789012345678901234567890123456789");
    }

    int rc = -1;
    char captured[512] = {0};
    run_captured(session, "/compact", &rc, captured, sizeof(captured));

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_size_t(20, session->session_data.conversation.count);
    TEST_ASSERT_NOT_NULL(strstr(captured, "Summary failed; nothing was compacted (all 20 messages kept)"));
    free_session(session);
}

void test_compact_small_conversation_is_noop(void) {
    slash_commands_init(NULL);
    AgentSession *session = make_session();
    seed_session(session);

    int rc = -1;
    char captured[512] = {0};
    run_captured(session, "/compact", &rc, captured, sizeof(captured));

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_size_t(2, session->session_data.conversation.count);
    TEST_ASSERT_NOT_NULL(strstr(captured, "Nothing to compact"));
    free_session(session);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_register_and_dispatch);
    RUN_TEST(test_dispatch_with_args);
    RUN_TEST(test_dispatch_strips_leading_spaces);
    RUN_TEST(test_dispatch_unknown_command);
    RUN_TEST(test_handler_error_not_forwarded);
    RUN_TEST(test_dispatch_null_line);
    RUN_TEST(test_dispatch_no_slash_prefix);
    RUN_TEST(test_dispatch_correct_handler);
    RUN_TEST(test_turn_commands);
    RUN_TEST(test_dispatch_prefix_not_matched);
    RUN_TEST(test_dispatch_passes_session);
    RUN_TEST(test_dispatch_returns_handler_result);
    RUN_TEST(test_register_overflow);
    RUN_TEST(test_cleanup_resets);
    RUN_TEST(test_empty_registry);
    RUN_TEST(test_unknown_command_message_first_token_only);
    RUN_TEST(test_clear_and_new_are_turn_commands);
    RUN_TEST(test_clear_resets_session);
    RUN_TEST(test_clear_empty_session_reports_zero);
    RUN_TEST(test_new_is_alias_for_clear);
    RUN_TEST(test_compact_is_turn_command);
    RUN_TEST(test_compact_keeps_conversation_when_summary_fails);
    RUN_TEST(test_compact_small_conversation_is_noop);

    return UNITY_END();
}
