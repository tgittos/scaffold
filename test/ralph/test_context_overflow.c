/*
 * Test: reactive context-overflow recovery
 *
 * A request the provider rejects as too long for the context window, or that
 * stops on a length limit without producing anything, is compacted and sent
 * again exactly once. Other failures are not retried.
 */

#include "unity.h"
#include "agent/session.h"
#include "agent/session_configurator.h"
#include "db/hnswlib_wrapper.h"
#include "mock_api_server.h"
#include "session/conversation_tracker.h"
#include "util/app_home.h"
#include "util/config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void hnswlib_clear_all(void);

/* Captured from oMLX 0.8.6rc1 for an oversized request. */
static const char OMLX_OVERFLOW[] =
    "{\"error\":{\"message\":\"Prompt is too long: 300052 tokens > 262144 maximum context length\","
    "\"type\":\"invalid_request_error\",\"param\":null,\"code\":\"context_length_exceeded\"}}";

static const char BAD_KEY[] =
    "{\"error\":{\"message\":\"Incorrect API key provided\",\"type\":\"invalid_request_error\","
    "\"code\":\"invalid_api_key\"}}";

static const char SSE_LENGTH_EMPTY[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"length\"}]}\n\n"
    "data: [DONE]\n\n";

static const char SSE_FINAL_TEXT[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"All done.\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
    "data: [DONE]\n\n";

static const char JSON_FINAL_TEXT[] =
    "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"All done.\"},"
    "\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":3,\"total_tokens\":13}}";

static const char JSON_LENGTH_EMPTY[] =
    "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"\"},"
    "\"finish_reason\":\"length\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":1,\"total_tokens\":11}}";

static const char JSON_SUMMARY[] =
    "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"SUMMARY\"},"
    "\"finish_reason\":\"stop\"}]}";

#define HISTORY_MESSAGES 11
#define HISTORY_MESSAGE_CHARS 20000

typedef struct {
    int call_count;
    int failures;            /* calls answered with first_body before success */
    int failure_status;
    const char* first_body;
    const char* success_body;
    int summary_calls;
    int summary_status;      /* status for summary requests; 0 means 200 */
} CallScript;

static MockAPIServer g_server;
static MockAPIResponse g_response;
static AgentSession g_session;
static int g_server_running;
static int g_session_live;

static char* scripted_callback(const char* request_body, void* user_data) {
    CallScript* script = (CallScript*)user_data;
    if (strstr(request_body, "Summarize this conversation segment") != NULL) {
        script->summary_calls++;
        g_response.response_code = script->summary_status ? script->summary_status : 200;
        return strdup(JSON_SUMMARY);
    }
    int call = ++script->call_count;
    if (call <= script->failures) {
        g_response.response_code = script->failure_status;
        return strdup(script->first_body);
    }
    g_response.response_code = 200;
    return strdup(script->success_body);
}

static void start_session(CallScript* script, int streaming) {
    memset(&g_server, 0, sizeof(g_server));
    memset(&g_response, 0, sizeof(g_response));
    g_server.port = MOCK_SERVER_DEFAULT_PORT;
    g_response.endpoint = "/v1/chat/completions";
    g_response.method = "POST";
    g_response.response_code = 200;
    g_response.callback = scripted_callback;
    g_response.callback_data = script;
    g_server.responses = &g_response;
    g_server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&g_server));
    g_server_running = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&g_server, 1000));

    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);

    memset(&g_session, 0, sizeof(g_session));
    TEST_ASSERT_EQUAL_INT(0, session_init(&g_session));
    g_session_live = 1;
    TEST_ASSERT_EQUAL_INT(0, session_load_config(&g_session));
    config_set("api_max_retries", "0");
    free(g_session.session_data.config.api_url);
    g_session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    g_session.session_data.config.enable_streaming = streaming;
    g_session.session_data.config.context_window = 100000;
    g_session.session_data.config.max_tokens = -1;

    /* Above the overflow compaction target, below every proactive threshold. */
    ConversationHistory* h = &g_session.session_data.conversation;
    cleanup_conversation_history(h);
    init_conversation_history(h);
    char* filler = malloc(HISTORY_MESSAGE_CHARS + 1);
    TEST_ASSERT_NOT_NULL(filler);
    memset(filler, 'x', HISTORY_MESSAGE_CHARS);
    filler[HISTORY_MESSAGE_CHARS] = '\0';
    for (int i = 0; i < HISTORY_MESSAGES; i++) {
        TEST_ASSERT_EQUAL_INT(0, append_conversation_message(h, i % 2 == 0 ? "user" : "assistant", filler));
    }
    free(filler);
}

static const ConversationMessage* last_message(void) {
    const ConversationHistory* h = &g_session.session_data.conversation;
    TEST_ASSERT_TRUE(h->count > 0);
    return &h->data[h->count - 1];
}

void setUp(void) {
    app_home_init(NULL);
    hnswlib_clear_all();
}

void tearDown(void) {
    if (g_session_live) { session_cleanup(&g_session); g_session_live = 0; }
    if (g_server_running) { mock_api_server_stop(&g_server); g_server_running = 0; }
    unsetenv("API_URL");
    unsetenv("MODEL");
    config_cleanup();
    app_home_cleanup();
}

void test_streaming_overflow_compacts_and_retries(void) {
    CallScript script = { .failures = 1, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = SSE_FINAL_TEXT };
    start_session(&script, 1);

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_TRUE(g_session.session_data.conversation.count < HISTORY_MESSAGES);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

void test_streaming_persistent_overflow_retries_once(void) {
    CallScript script = { .failures = 1000, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = SSE_FINAL_TEXT };
    start_session(&script, 1);

    TEST_ASSERT_EQUAL_INT(-1, session_continue(&g_session));
    TEST_ASSERT_EQUAL_INT(2, script.call_count);
}

void test_streaming_length_without_output_retries(void) {
    CallScript script = { .failures = 1, .failure_status = 200,
                          .first_body = SSE_LENGTH_EMPTY, .success_body = SSE_FINAL_TEXT };
    start_session(&script, 1);

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

void test_streaming_other_error_is_not_retried(void) {
    CallScript script = { .failures = 1000, .failure_status = 401,
                          .first_body = BAD_KEY, .success_body = SSE_FINAL_TEXT };
    start_session(&script, 1);

    TEST_ASSERT_EQUAL_INT(-1, session_continue(&g_session));
    TEST_ASSERT_EQUAL_INT(1, script.call_count);
    TEST_ASSERT_EQUAL_INT(HISTORY_MESSAGES, (int)g_session.session_data.conversation.count);
}

void test_buffered_overflow_compacts_and_retries(void) {
    CallScript script = { .failures = 1, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = JSON_FINAL_TEXT };
    start_session(&script, 0);

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_TRUE(g_session.session_data.conversation.count < HISTORY_MESSAGES);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

void test_buffered_length_without_output_retries(void) {
    CallScript script = { .failures = 1, .failure_status = 200,
                          .first_body = JSON_LENGTH_EMPTY, .success_body = JSON_FINAL_TEXT };
    start_session(&script, 0);

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

void test_buffered_persistent_overflow_retries_once(void) {
    CallScript script = { .failures = 1000, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = JSON_FINAL_TEXT };
    start_session(&script, 0);

    TEST_ASSERT_EQUAL_INT(-1, session_continue(&g_session));
    TEST_ASSERT_EQUAL_INT(2, script.call_count);
}

static void enable_summaries(void) {
    free(g_session.session_data.config.api_key);
    g_session.session_data.config.api_key = strdup("key");
    g_session.session_data.config.api_type = 0;
}

void test_overflow_summarizes_dropped_messages(void) {
    CallScript script = { .failures = 1, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = SSE_FINAL_TEXT };
    start_session(&script, 1);
    enable_summaries();

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_EQUAL_INT(1, script.summary_calls);
    TEST_ASSERT_EQUAL_STRING("SUMMARY", g_session.session_data.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

void test_overflow_failed_summary_still_trims_and_retries(void) {
    CallScript script = { .failures = 1, .failure_status = 400,
                          .first_body = OMLX_OVERFLOW, .success_body = SSE_FINAL_TEXT,
                          .summary_status = 500 };
    start_session(&script, 1);
    enable_summaries();

    TEST_ASSERT_EQUAL_INT(0, session_continue(&g_session));

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_TRUE(script.summary_calls >= 1);
    TEST_ASSERT_NULL(g_session.session_data.rolling_summary.summary_text);
    TEST_ASSERT_TRUE(g_session.session_data.conversation.count < HISTORY_MESSAGES);
    TEST_ASSERT_EQUAL_STRING("All done.", last_message()->content);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_streaming_overflow_compacts_and_retries);
    RUN_TEST(test_streaming_persistent_overflow_retries_once);
    RUN_TEST(test_streaming_length_without_output_retries);
    RUN_TEST(test_streaming_other_error_is_not_retried);
    RUN_TEST(test_buffered_overflow_compacts_and_retries);
    RUN_TEST(test_buffered_length_without_output_retries);
    RUN_TEST(test_buffered_persistent_overflow_retries_once);
    RUN_TEST(test_overflow_summarizes_dropped_messages);
    RUN_TEST(test_overflow_failed_summary_still_trims_and_retries);
    return UNITY_END();
}
