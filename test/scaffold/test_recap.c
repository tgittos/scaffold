#include "unity.h"
#include "agent/session.h"
#include "session/session_manager.h"
#include "session/conversation_tracker.h"
#include "agent/recap.h"
#include "agent/repl.h"
#include "plugin/plugin_manager.h"
#include "ui/status_line.h"
#include "mock_api_server.h"
#include "util/app_home.h"
#include "llm/llm_client.h"

#include <cJSON.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

static AgentSession g_session;

static void init_bare_session(AgentSession* s) {
    memset(s, 0, sizeof(*s));
    session_data_init(&s->session_data);
}

static void cleanup_bare_session(AgentSession* s) {
    session_data_cleanup(&s->session_data);
}

void setUp(void) {}
void tearDown(void) {}

void test_recap_null_session(void) {
    int result = session_generate_recap(NULL, 5);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_recap_empty_conversation(void) {
    init_bare_session(&g_session);

    int result = session_generate_recap(&g_session, 5);
    TEST_ASSERT_EQUAL_INT(0, result);

    cleanup_bare_session(&g_session);
}

void test_recap_does_not_persist_conversation(void) {
    init_bare_session(&g_session);

    append_conversation_message(&g_session.session_data.conversation, "user", "Hello");
    append_conversation_message(&g_session.session_data.conversation, "assistant", "Hi there!");
    append_conversation_message(&g_session.session_data.conversation, "user", "How are you?");

    int original_count = g_session.session_data.conversation.count;
    TEST_ASSERT_EQUAL_INT(3, original_count);

    int result = session_generate_recap(&g_session, 5);
    (void)result;

    TEST_ASSERT_EQUAL_INT(original_count, g_session.session_data.conversation.count);

    cleanup_bare_session(&g_session);
}

void test_recap_max_messages_zero_uses_default(void) {
    init_bare_session(&g_session);

    append_conversation_message(&g_session.session_data.conversation, "user", "Test message");

    int original_count = g_session.session_data.conversation.count;

    int result = session_generate_recap(&g_session, 0);
    (void)result;

    TEST_ASSERT_EQUAL_INT(original_count, g_session.session_data.conversation.count);

    cleanup_bare_session(&g_session);
}

void test_recap_skips_tool_messages(void) {
    init_bare_session(&g_session);

    append_conversation_message(&g_session.session_data.conversation, "user", "Run a command");
    append_tool_message(&g_session.session_data.conversation, "Command output", "call_123", "shell");
    append_conversation_message(&g_session.session_data.conversation, "assistant", "Here's the result");

    int original_count = g_session.session_data.conversation.count;
    TEST_ASSERT_EQUAL_INT(3, original_count);

    int result = session_generate_recap(&g_session, 5);
    (void)result;

    TEST_ASSERT_EQUAL_INT(original_count, g_session.session_data.conversation.count);

    cleanup_bare_session(&g_session);
}

void test_greet_null_args(void) {
    init_bare_session(&g_session);

    TEST_ASSERT_EQUAL_INT(-1, recap_greet(NULL, "scaffold"));
    TEST_ASSERT_EQUAL_INT(-1, recap_greet(&g_session, NULL));

    cleanup_bare_session(&g_session);
}

void test_greet_does_not_persist_conversation(void) {
    init_bare_session(&g_session);

    int result = recap_greet(&g_session, "scaffold");
    (void)result;

    TEST_ASSERT_EQUAL_INT(0, g_session.session_data.conversation.count);

    cleanup_bare_session(&g_session);
}

/* --- greeting tests --- */

static int g_greeting_request_count = 0;

static char* count_greeting_request(const char* request_body, void* user_data) {
    (void)request_body;
    int* count = (int*)user_data;
    (*count)++;
    return NULL;
}

void test_startup_greeting_makes_no_request(void) {
    g_greeting_request_count = 0;

    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = "{}";
    responses[0].response_code = 200;
    responses[0].callback = count_greeting_request;
    responses[0].callback_data = &g_greeting_request_count;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    /* conversation.count == 0: new session */

    /* Suppress stdout (banner text) during the call */
    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);

    repl_show_greeting(&session, false, 0, 0);

    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    mock_api_server_stop(&server);
    cleanup_bare_session(&session);

    TEST_ASSERT_EQUAL_INT(0, g_greeting_request_count);
}

void test_resume_banner_text(void) {
    AgentSession session;
    init_bare_session(&session);

    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    append_conversation_message(&session.session_data.conversation, "assistant", "Hi there!");
    append_conversation_message(&session.session_data.conversation, "user", "How are you?");
    append_conversation_message(&session.session_data.conversation, "assistant", "I'm good!");

    /* Capture stdout */
    int pipefd[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(pipefd));
    int saved_out = dup(STDOUT_FILENO);
    dup2(pipefd[1], STDOUT_FILENO);
    close(pipefd[1]);

    time_t fake_now = time(NULL);
    time_t fake_last = fake_now - 7200; /* 2 hours ago */
    repl_show_greeting(&session, false, fake_last, fake_now);

    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    char buf[512] = {0};
    ssize_t n = read(pipefd[0], buf, sizeof(buf) - 1);
    close(pipefd[0]);
    if (n > 0) buf[n] = '\0';

    cleanup_bare_session(&session);

    TEST_ASSERT_TRUE(strstr(buf, "Resumed session: 4 messages") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "/recap for a summary.") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "2h ago") != NULL);
}

static const char* THINKING_SSE_BODY =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\","
    "\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\","
    "\"reasoning_content\":\"Thinking...\",\"content\":\"\"},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\","
    "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"Hello\"},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\","
    "\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}],"
    "\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

void test_thinking_clears_busy(void) {
    app_home_init(NULL);
    llm_client_init();

    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = THINKING_SSE_BODY;
    responses[0].response_code = 200;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    session.session_data.config.api_url =
        strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    session.session_data.config.system_prompt = strdup("You are helpful.");
    session.session_data.config.max_tokens_param = "max_tokens";
    session.session_data.config.max_tokens = 300;

    status_line_init();
    status_line_set_model("gpt-4o", 1000);
    status_line_update_tokens(500, 0);

    /* Suppress streaming output during the call */
    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);

    int result = session_generate_recap(&session, 5);
    (void)result;

    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    /* After a thinking callback fires, the status line must be idle */
    TEST_ASSERT_FALSE(status_line_is_busy());

    /* A recap is not part of the conversation, so context usage is unchanged. */
    char ctx[64];
    status_line_format_context(ctx, sizeof(ctx));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(ctx, "50.0%"), ctx);

    status_line_cleanup();
    mock_api_server_stop(&server);
    cleanup_bare_session(&session);
    llm_client_cleanup();
    app_home_cleanup();
}

static char* capture_request(const char* request_body, void* user_data) {
    char** out = (char**)user_data;
    free(*out);
    *out = strdup(request_body);
    return NULL;
}

void test_recap_omits_session_system_prompt(void) {
    app_home_init(NULL);
    llm_client_init();
    char* body = NULL;
    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = "{}";
    responses[0].response_code = 200;
    responses[0].callback = capture_request;
    responses[0].callback_data = &body;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    session.session_data.config.system_prompt = strdup("TOOLS-PROMPT-MARKER");
    session.session_data.config.max_tokens_param = "max_tokens";

    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);
    session_generate_recap(&session, 5);
    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    mock_api_server_stop(&server);
    cleanup_bare_session(&session);
    llm_client_cleanup();
    app_home_cleanup();

    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_NULL_MESSAGE(strstr(body, "TOOLS-PROMPT-MARKER"), body);
    TEST_ASSERT_NOT_NULL(strstr(body, "Hello"));
    free(body);
}

/* The recap's deliberately minimal system prompt still carries the Session
 * Times block, so a recap knows about restarts, and nothing else of the
 * dynamic context rides along. */
void test_recap_includes_session_times(void) {
    app_home_init(NULL);
    llm_client_init();
    char* body = NULL;
    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = "{}";
    responses[0].response_code = 200;
    responses[0].callback = capture_request;
    responses[0].callback_data = &body;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    session.session_data.config.system_prompt = strdup("TOOLS-PROMPT-MARKER");
    session.session_data.config.max_tokens_param = "max_tokens";
    session.mode_name = "repl";
    session.harness_start_time = time(NULL) - 300;
    session.previous_session_end = time(NULL) - 900;

    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);
    session_generate_recap(&session, 5);
    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    mock_api_server_stop(&server);
    cleanup_bare_session(&session);
    llm_client_cleanup();
    app_home_cleanup();

    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "# Session Times"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "scaffold process started at"), body);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(body, "previous session's last stored message"), body);
    /* The rest of the dynamic context and the tool prompt stay out. */
    TEST_ASSERT_NULL_MESSAGE(strstr(body, "TOOLS-PROMPT-MARKER"), body);
    TEST_ASSERT_NULL_MESSAGE(strstr(body, "Your Internal Todo List State"), body);
    free(body);
}

/* The request body of a recap run with the given response budget settings. */
static char* recap_request_body(int max_tokens, int context_window) {
    app_home_init(NULL);
    llm_client_init();
    char* body = NULL;
    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = "{}";
    responses[0].response_code = 200;
    responses[0].callback = capture_request;
    responses[0].callback_data = &body;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    session.session_data.config.max_tokens_param = "max_tokens";
    session.session_data.config.max_tokens = max_tokens;
    session.session_data.config.context_window = context_window;

    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);
    session_generate_recap(&session, 5);
    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    mock_api_server_stop(&server);
    cleanup_bare_session(&session);
    llm_client_cleanup();
    app_home_cleanup();
    TEST_ASSERT_NOT_NULL(body);
    return body;
}

static int body_max_tokens(const char* body) {
    const char* field = strstr(body, "\"max_tokens\":");
    TEST_ASSERT_NOT_NULL_MESSAGE(field, body);
    return atoi(field + strlen("\"max_tokens\":"));
}

/* A recap gets the same response budget as a turn: the configured one, else what the window leaves. */
void test_recap_uses_the_turn_response_budget(void) {
    char* body = recap_request_body(4321, 128000);
    TEST_ASSERT_EQUAL_INT(4321, body_max_tokens(body));
    free(body);

    body = recap_request_body(-1, 128000);
    TEST_ASSERT_TRUE_MESSAGE(body_max_tokens(body) > 4096, body);
    free(body);
}

/* --- plugin hooks --- */

static char g_plugin_dir[256];
static char g_plugin_log[320];

static int remove_tree_cb(const char* path, const struct stat* sb, int type, struct FTW* ftw) {
    (void)sb; (void)type; (void)ftw;
    return remove(path);
}

/* A shell-script plugin logging every request to g_plugin_log; it subscribes
 * to post_llm_response and turn_end. */
static void write_hook_plugin(void) {
    snprintf(g_plugin_dir, sizeof(g_plugin_dir), "/tmp/scaffold_recap_hooks_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_plugin_dir));
    app_home_init(g_plugin_dir);
    snprintf(g_plugin_log, sizeof(g_plugin_log), "%s/hooks.log", g_plugin_dir);
    char plugins[300], path[330];
    snprintf(plugins, sizeof(plugins), "%s/plugins", g_plugin_dir);
    mkdir(plugins, 0755);
    snprintf(path, sizeof(path), "%s/hook-log", plugins);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
        "#!/bin/bash\n"
        "D='%s'\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  echo \"$line\" >> \"$D/hooks.log\"\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"hook-log\",\"version\":\"1.0.0\",\"description\":\"t\",\"priority\":500,\"hooks\":[\"post_llm_response\",\"turn_end\"],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
        "    *)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\"}}' ;;\n"
        "  esac\n"
        "done\n", g_plugin_dir);
    fclose(f);
    chmod(path, 0755);
}

static int start_hook_plugin(AgentSession* s) {
    plugin_manager_init(&s->plugin_manager);
    plugin_manager_set_context(&s->plugin_manager, "repl", "recap-test");
    plugin_manager_discover(&s->plugin_manager);
    plugin_manager_start_all(&s->plugin_manager, NULL);
    return s->plugin_manager.count == 1 && s->plugin_manager.plugins[0].initialized;
}

static char* read_hook_log(void) {
    FILE* f = fopen(g_plugin_log, "r");
    char* buf = calloc(1, 65536);
    if (buf == NULL) {
        if (f != NULL) fclose(f);
        return NULL;
    }
    if (f != NULL) {
        size_t n = fread(buf, 1, 65535, f);
        buf[n] = '\0';
        fclose(f);
    }
    return buf;
}

/* Runs a recap against the mock server with the hook-log plugin loaded and
 * returns the plugin's log. */
static char* run_recap_with_hooks(const char* response_body) {
    write_hook_plugin();
    llm_client_init();

    MockAPIResponse responses[1];
    memset(responses, 0, sizeof(responses));
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_body = response_body;
    responses[0].response_code = 200;

    MockAPIServer server;
    memset(&server, 0, sizeof(server));
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    AgentSession session;
    init_bare_session(&session);
    append_conversation_message(&session.session_data.conversation, "user", "Hello");
    append_conversation_message(&session.session_data.conversation, "assistant", "Hi there");
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    session.session_data.config.api_key = strdup("test-key");
    session.session_data.config.model = strdup("gpt-4o");
    session.session_data.config.max_tokens_param = "max_tokens";
    int plugin_started = start_hook_plugin(&session);

    int devnull = open("/dev/null", O_WRONLY);
    int saved_out = dup(STDOUT_FILENO);
    dup2(devnull, STDOUT_FILENO);
    close(devnull);
    int result = session_generate_recap(&session, 5);
    fflush(stdout);
    dup2(saved_out, STDOUT_FILENO);
    close(saved_out);

    mock_api_server_stop(&server);
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup_bare_session(&session);
    llm_client_cleanup();
    char* log = read_hook_log();
    app_home_cleanup();
    nftw(g_plugin_dir, remove_tree_cb, 8, FTW_DEPTH | FTW_PHYS);
    g_plugin_dir[0] = '\0';
    TEST_ASSERT_EQUAL_INT(1, plugin_started);
    TEST_ASSERT_EQUAL_INT(0, result);
    return log;
}

static const char RECAP_HOOK_SSE_BODY[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"The work \"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"left off here.\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
    "data: [DONE]\n\n";

static const char RECAP_HOOK_SSE_ERROR_BODY[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"Partial\"}}]}\n\n"
    "data: {\"error\":{\"message\":\"boom\"}}\n\n"
    "data: [DONE]\n\n";

/* The first log line containing needle, as a NUL-terminated copy. */
static char* copy_log_line(const char* log, const char* needle) {
    const char* p = log;
    while (*p) {
        const char* nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char* hit = strstr(p, needle);
        if (hit != NULL && (size_t)(hit - p) < len) {
            char* line = calloc(1, len + 1);
            memcpy(line, p, len);
            return line;
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    return NULL;
}

static int count_log_occurrences(const char* log, const char* needle) {
    int n = 0;
    if (log == NULL) return 0;
    for (const char* p = strstr(log, needle); p != NULL; p = strstr(p + 1, needle)) n++;
    return n;
}

/* A finished recap reply reaches plugins as one post_llm_response with the
 * full streamed text and no tool calls; turn_end belongs to the command's
 * turn, not the recap itself. */
void test_recap_streams_reply_to_post_llm_response_hook(void) {
    char* log = run_recap_with_hooks(RECAP_HOOK_SSE_BODY);

    TEST_ASSERT_EQUAL_INT(1, count_log_occurrences(log, "\"method\":\"hook/post_llm_response\""));
    TEST_ASSERT_EQUAL_INT(0, count_log_occurrences(log, "\"method\":\"hook/turn_end\""));

    char* line = copy_log_line(log, "\"method\":\"hook/post_llm_response\"");
    TEST_ASSERT_NOT_NULL_MESSAGE(line, log);
    cJSON* request = cJSON_Parse(line);
    TEST_ASSERT_NOT_NULL(request);
    cJSON* params = cJSON_GetObjectItem(request, "params");
    TEST_ASSERT_NOT_NULL(params);
    cJSON* text = cJSON_GetObjectItem(params, "text");
    TEST_ASSERT_TRUE(cJSON_IsString(text));
    TEST_ASSERT_EQUAL_STRING("The work left off here.", text->valuestring);
    cJSON* tool_calls = cJSON_GetObjectItem(params, "tool_calls");
    TEST_ASSERT_TRUE(cJSON_IsArray(tool_calls));
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetArraySize(tool_calls));

    cJSON_Delete(request);
    free(line);
    free(log);
}

/* A stream that errors in band after partial text delivers nothing to plugins. */
void test_recap_stream_error_fires_no_hook(void) {
    char* log = run_recap_with_hooks(RECAP_HOOK_SSE_ERROR_BODY);
    TEST_ASSERT_EQUAL_INT(0, count_log_occurrences(log, "\"method\":\"hook/post_llm_response\""));
    free(log);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_recap_omits_session_system_prompt);
    RUN_TEST(test_recap_includes_session_times);
    RUN_TEST(test_recap_uses_the_turn_response_budget);
    RUN_TEST(test_recap_streams_reply_to_post_llm_response_hook);
    RUN_TEST(test_recap_stream_error_fires_no_hook);

    RUN_TEST(test_recap_null_session);
    RUN_TEST(test_recap_empty_conversation);
    RUN_TEST(test_recap_does_not_persist_conversation);
    RUN_TEST(test_recap_max_messages_zero_uses_default);
    RUN_TEST(test_recap_skips_tool_messages);
    RUN_TEST(test_greet_null_args);
    RUN_TEST(test_greet_does_not_persist_conversation);
    RUN_TEST(test_startup_greeting_makes_no_request);
    RUN_TEST(test_resume_banner_text);
    RUN_TEST(test_thinking_clears_busy);

    return UNITY_END();
}
