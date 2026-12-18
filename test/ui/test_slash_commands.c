#include "../../test/unity/unity.h"
#include "ui/slash_commands.h"
#include "agent/session.h"
#include "session/conversation_tracker.h"
#include "session/rolling_summary.h"
#include "plugin/plugin_protocol.h"
#include <pthread.h>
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

static AgentSession g_plugin_session;
static void free_fake_plugins(AgentSession *session);

static char g_err_path[64];
static int g_saved_err = -1;

static void begin_err_capture(void) {
    strcpy(g_err_path, "/tmp/test_slash_stderr.XXXXXX");
    int fd = mkstemp(g_err_path);
    TEST_ASSERT_TRUE(fd >= 0);
    fflush(stderr);
    g_saved_err = dup(STDERR_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);
}

static void end_err_capture(char *err, size_t err_size) {
    fflush(stderr);
    dup2(g_saved_err, STDERR_FILENO);
    close(g_saved_err);
    FILE *in = fopen(g_err_path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(err, 1, err_size - 1, in);
    err[n] = '\0';
    fclose(in);
    remove(g_err_path);
}

void setUp(void) {
    slash_commands_cleanup();
    reset_tracking();
}

void tearDown(void) {
    slash_commands_cleanup();
    free_fake_plugins(&g_plugin_session);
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
    static char names[257][8];
    for (int i = 0; i < 256; i++) {
        snprintf(names[i], sizeof(names[i]), "x-%d", i);
        TEST_ASSERT_EQUAL_INT(0, slash_command_register(names[i], "desc", mock_handler_a));
    }
    snprintf(names[256], sizeof(names[256]), "x-256");
    char err[256] = {0};
    begin_err_capture();
    int rc = slash_command_register(names[256], "desc", mock_handler_a);
    end_err_capture(err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NOT_NULL(strstr(err, "Warning: slash command 'x-256' refused (command table full)"));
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

void test_get_infos_reflects_registration(void) {
    slash_command_register("foo", "desc", mock_handler_a);
    SlashCommandInfo infos[256];
    int n = slash_commands_get_infos(infos, 256);
    TEST_ASSERT_TRUE(n >= 1);
    int found = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(infos[i].name, "foo") == 0) found = 1;
    }
    TEST_ASSERT_TRUE(found);
}

typedef struct {
    const char *name;
    int turn;
} FakeCommand;

static AgentSession *make_plugin_session(void) {
    memset(&g_plugin_session, 0, sizeof(g_plugin_session));
    return &g_plugin_session;
}

static void add_fake_plugin(AgentSession *session, const char *name,
                            const FakeCommand *cmds, int count) {
    PluginManager *mgr = &session->plugin_manager;
    PluginProcess *p = &mgr->plugins[mgr->count++];
    p->initialized = 1;
    p->manifest.name = strdup(name);
    p->manifest.commands = calloc((size_t)count, sizeof(PluginCommand));
    for (int i = 0; i < count; i++) {
        p->manifest.commands[i].name = strdup(cmds[i].name);
        p->manifest.commands[i].description = strdup("Deploy it");
        p->manifest.commands[i].turn = cmds[i].turn;
        p->manifest.commands[i].timeout_ms = 5000;
    }
    p->manifest.command_count = count;
    pthread_mutex_init(&p->ipc_lock, NULL);
}

static void free_fake_plugins(AgentSession *session) {
    PluginManager *mgr = &session->plugin_manager;
    for (int i = 0; i < mgr->count; i++) {
        plugin_manifest_cleanup(&mgr->plugins[i].manifest);
        pthread_mutex_destroy(&mgr->plugins[i].ipc_lock);
    }
    mgr->count = 0;
}

static int count_infos_named(const char *name) {
    SlashCommandInfo infos[256];
    int n = slash_commands_get_infos(infos, 256);
    int count = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(infos[i].name, name) == 0) count++;
    }
    return count;
}

static void read_capture(const char *path, char *out, size_t out_size) {
    FILE *in = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(out, 1, out_size - 1, in);
    out[n] = '\0';
    fclose(in);
    remove(path);
}

/* Dispatches line with stdout and stderr captured into out and err. */
static int dispatch_captured(AgentSession *session, const char *line,
                             char *out, size_t out_size, char *err, size_t err_size) {
    char out_path[] = "/tmp/test_slash_stdout.XXXXXX";
    char err_path[] = "/tmp/test_slash_stderr.XXXXXX";
    int out_fd = mkstemp(out_path);
    int err_fd = mkstemp(err_path);
    TEST_ASSERT_TRUE(out_fd >= 0 && err_fd >= 0);
    fflush(stdout);
    fflush(stderr);
    int saved_out = dup(STDOUT_FILENO);
    int saved_err = dup(STDERR_FILENO);
    dup2(out_fd, STDOUT_FILENO);
    dup2(err_fd, STDERR_FILENO);
    close(out_fd);
    close(err_fd);

    int rc = slash_command_dispatch(line, session);

    fflush(stdout);
    fflush(stderr);
    dup2(saved_out, STDOUT_FILENO);
    dup2(saved_err, STDERR_FILENO);
    close(saved_out);
    close(saved_err);

    read_capture(out_path, out, out_size);
    read_capture(err_path, err, err_size);
    return rc;
}

void test_built_in_wins_over_plugin_command(void) {
    AgentSession *session = make_plugin_session();
    const FakeCommand cmds[] = {{"deploy", 0}, {"help", 0}};
    add_fake_plugin(session, "voice-a", cmds, 2);
    char init_err[512] = {0};
    begin_err_capture();
    slash_commands_init(session);
    end_err_capture(init_err, sizeof(init_err));
    TEST_ASSERT_NOT_NULL(strstr(init_err, "Warning: slash command 'help' refused (name already registered)"));

    TEST_ASSERT_EQUAL_INT(1, count_infos_named("help"));
    TEST_ASSERT_EQUAL_INT(1, count_infos_named("deploy"));

    char out[4096] = {0};
    char err[1024] = {0};
    TEST_ASSERT_EQUAL_INT(0, dispatch_captured(session, "/help", out, sizeof(out), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(out, "/help"));
    TEST_ASSERT_NOT_NULL(strstr(out, "/deploy"));
}

void test_plugin_vs_plugin_first_wins(void) {
    AgentSession *session = make_plugin_session();
    const FakeCommand cmds[] = {{"deploy", 0}};
    add_fake_plugin(session, "voice-a", cmds, 1);
    add_fake_plugin(session, "voice-b", cmds, 1);
    char init_err[512] = {0};
    begin_err_capture();
    slash_commands_init(session);
    end_err_capture(init_err, sizeof(init_err));
    TEST_ASSERT_NOT_NULL(strstr(init_err, "Warning: slash command 'deploy' refused (name already registered)"));

    char out[1024] = {0};
    char err[1024] = {0};
    TEST_ASSERT_EQUAL_INT(-1, dispatch_captured(session, "/deploy", out, sizeof(out), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "Error: /deploy: plugin 'voice-a': communication failed"));
    TEST_ASSERT_NULL(strstr(err, "plugin 'voice-b'"));
}

void test_intra_plugin_duplicate_first_wins(void) {
    AgentSession *session = make_plugin_session();
    const FakeCommand cmds[] = {{"deploy", 0}, {"deploy", 1}};
    add_fake_plugin(session, "voice-a", cmds, 2);
    char init_err[512] = {0};
    begin_err_capture();
    slash_commands_init(session);
    end_err_capture(init_err, sizeof(init_err));
    TEST_ASSERT_NOT_NULL(strstr(init_err, "Warning: slash command 'deploy' refused (name already registered)"));

    TEST_ASSERT_EQUAL_INT(1, count_infos_named("deploy"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_is_turn("/deploy"));
}

void test_plugin_command_turn_flag(void) {
    AgentSession *session = make_plugin_session();
    const FakeCommand cmds[] = {{"deploy", 1}, {"status", 0}};
    add_fake_plugin(session, "voice-a", cmds, 2);
    slash_commands_init(session);

    TEST_ASSERT_EQUAL_INT(1, slash_command_is_turn("/deploy"));
    TEST_ASSERT_EQUAL_INT(0, slash_command_is_turn("/status"));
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
    RUN_TEST(test_get_infos_reflects_registration);
    RUN_TEST(test_built_in_wins_over_plugin_command);
    RUN_TEST(test_plugin_vs_plugin_first_wins);
    RUN_TEST(test_intra_plugin_duplicate_first_wins);
    RUN_TEST(test_plugin_command_turn_flag);

    return UNITY_END();
}
