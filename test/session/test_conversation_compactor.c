#include "unity.h"
#include "session/conversation_compactor.h"
#include "session/conversation_tracker.h"
#include "agent/session.h"
#include "agent/agent.h"
#include <string.h>
#include <stdlib.h>
#include "util/app_home.h"
#include "session/rolling_summary.h"
#include "mock_api_server.h"
#include "llm/llm_client.h"
#include <cJSON.h>

void setUp(void) {
    app_home_init(NULL);
}

void tearDown(void) {
    // This is run after each test

    app_home_cleanup();
}

void test_compaction_config_init(void) {
    CompactionConfig config;
    compaction_config_init(&config);
    
    TEST_ASSERT_EQUAL_INT(10, config.preserve_recent_messages);
    TEST_ASSERT_GREATER_THAN_INT(0, config.background_threshold);
}

void test_should_background_compact_too_few_messages(void) {
    ConversationHistory conversation = {0};
    init_conversation_history(&conversation);
    
    // Add only 3 messages - not enough to trigger background trimming
    append_conversation_message(&conversation, "user", "Hello");
    append_conversation_message(&conversation, "assistant", "Hi there");
    append_conversation_message(&conversation, "user", "How are you?");
    
    CompactionConfig config;
    compaction_config_init(&config);
    
    int should_compact = should_background_compact(&conversation, &config, 10000);
    TEST_ASSERT_EQUAL_INT(0, should_compact);  // Should not compact
    
    cleanup_conversation_history(&conversation);
}

void test_should_background_compact_tokens_within_limit(void) {
    ConversationHistory conversation = {0};
    init_conversation_history(&conversation);
    
    // Add enough messages
    for (int i = 0; i < 20; i++) {
        append_conversation_message(&conversation, "user", "Message content");
        append_conversation_message(&conversation, "assistant", "Response content");
    }
    
    CompactionConfig config;
    compaction_config_init(&config);
    
    // Current tokens below threshold - should not compact
    int should_compact = should_background_compact(&conversation, &config, 1000);
    TEST_ASSERT_EQUAL_INT(0, should_compact);  // Should not compact
    
    cleanup_conversation_history(&conversation);
}

void test_should_background_compact_needs_compaction(void) {
    ConversationHistory conversation = {0};
    init_conversation_history(&conversation);
    
    // Add enough messages
    for (int i = 0; i < 20; i++) {
        append_conversation_message(&conversation, "user", "Message content");
        append_conversation_message(&conversation, "assistant", "Response content");
    }
    
    CompactionConfig config;
    compaction_config_init(&config);
    
    // Current tokens above threshold - should compact
    int should_compact = should_background_compact(&conversation, &config, config.background_threshold + 1000);
    TEST_ASSERT_EQUAL_INT(1, should_compact);  // Should compact
    
    cleanup_conversation_history(&conversation);
}

void test_cleanup_compaction_result(void) {
    CompactionResult result = {0};
    
    // Initialize with some test values
    result.messages_trimmed = 5;
    result.messages_after_trimming = 10;
    result.tokens_saved = 100;
    
    cleanup_compaction_result(&result);
    
    TEST_ASSERT_EQUAL_INT(0, result.messages_trimmed);
    TEST_ASSERT_EQUAL_INT(0, result.messages_after_trimming);
    TEST_ASSERT_EQUAL_INT(0, result.tokens_saved);
}

#define SUMMARY_PORT 18894
#define SUMMARY_URL "http://127.0.0.1:18894/v1/chat/completions"

static SessionData make_session_data(int message_count) {
    SessionData data;
    memset(&data, 0, sizeof(data));
    data.config.context_window = 100000;
    init_conversation_history(&data.conversation);
    rolling_summary_init(&data.rolling_summary);
    for (int i = 0; i < message_count; i++) {
        char text[32];
        snprintf(text, sizeof(text), "message %d", i);
        append_conversation_message(&data.conversation, i % 2 ? "assistant" : "user", text);
    }
    return data;
}

static void free_session_data(SessionData *data) {
    cleanup_conversation_history(&data->conversation);
    rolling_summary_cleanup(&data->rolling_summary);
}

static const char SSE_SUMMARY[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"SUMM\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ARY\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
    "data: [DONE]\n\n";

/* A reasoning model that spends its whole output budget thinking. */
static const char SSE_REASONING_ONLY[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"Let me think\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"length\"}]}\n\n"
    "data: [DONE]\n\n";

static void start_summary_server(MockAPIServer *server, MockAPIResponse *response) {
    memset(server, 0, sizeof(*server));
    response->endpoint = "/v1/chat/completions";
    response->method = "POST";
    response->response_code = 200;
    server->port = SUMMARY_PORT;
    server->responses = response;
    server->response_count = 1;
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(server, 1000));
    TEST_ASSERT_EQUAL_INT(0, llm_client_init());
}

static void stop_summary_server(MockAPIServer *server) {
    mock_api_server_stop(server);
    llm_client_cleanup();
}

static void point_at_summary_server(SessionData *data) {
    data->config.api_url = (char *)SUMMARY_URL;
    data->config.api_key = (char *)"key";
    data->config.model = (char *)"test-model";
    data->config.max_tokens = -1;
}

void test_compact_to_recent_summarizes_and_keeps_recent(void) {
    MockAPIServer server;
    MockAPIResponse response = {.response_body = SSE_SUMMARY};
    start_summary_server(&server, &response);

    SessionData data = make_session_data(15);
    point_at_summary_server(&data);
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    int rc = compact_conversation_to_recent(&data, &config, &result);
    stop_summary_server(&server);

    TEST_ASSERT_EQUAL_INT(COMPACT_SUCCESS_TRIMMED, rc);
    TEST_ASSERT_EQUAL_INT(5, result.messages_trimmed);
    TEST_ASSERT_EQUAL_INT(1, result.summarized);
    TEST_ASSERT_EQUAL_size_t(10, data.conversation.count);
    TEST_ASSERT_EQUAL_STRING("message 5", data.conversation.data[0].content);
    TEST_ASSERT_EQUAL_STRING("SUMMARY", data.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_INT(5, data.rolling_summary.messages_summarized);
    free_session_data(&data);
}

void test_compact_to_recent_keeps_messages_when_summary_fails(void) {
    SessionData data = make_session_data(15);
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    TEST_ASSERT_EQUAL_INT(COMPACT_ERROR, compact_conversation_to_recent(&data, &config, &result));
    TEST_ASSERT_EQUAL_INT(0, result.messages_trimmed);
    TEST_ASSERT_EQUAL_size_t(15, data.conversation.count);
    TEST_ASSERT_EQUAL_STRING("message 0", data.conversation.data[0].content);
    TEST_ASSERT_NULL(data.rolling_summary.summary_text);
    free_session_data(&data);
}

void test_compact_to_recent_keeps_messages_when_reply_has_only_reasoning(void) {
    MockAPIServer server;
    MockAPIResponse response = {.response_body = SSE_REASONING_ONLY};
    start_summary_server(&server, &response);

    SessionData data = make_session_data(15);
    point_at_summary_server(&data);
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    int rc = compact_conversation_to_recent(&data, &config, &result);
    stop_summary_server(&server);

    TEST_ASSERT_EQUAL_INT(COMPACT_ERROR, rc);
    TEST_ASSERT_EQUAL_size_t(15, data.conversation.count);
    TEST_ASSERT_NULL(data.rolling_summary.summary_text);
    free_session_data(&data);
}

static char *g_summary_request;

static char *capture_summary_request(const char *request_body, void *user_data) {
    (void)user_data;
    free(g_summary_request);
    g_summary_request = strdup(request_body);
    return strdup(SSE_SUMMARY);
}

void test_summary_request_uses_session_response_budget(void) {
    MockAPIServer server;
    MockAPIResponse response = {.callback = capture_summary_request};
    start_summary_server(&server, &response);
    g_summary_request = NULL;

    SessionData data = make_session_data(15);
    point_at_summary_server(&data);
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    int rc = compact_conversation_to_recent(&data, &config, &result);
    stop_summary_server(&server);

    TEST_ASSERT_EQUAL_INT(COMPACT_SUCCESS_TRIMMED, rc);
    TEST_ASSERT_NOT_NULL(g_summary_request);
    cJSON *body = cJSON_Parse(g_summary_request);
    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(body, "stream")));
    const cJSON *max_tokens = cJSON_GetObjectItem(body, "max_tokens");
    TEST_ASSERT_TRUE(cJSON_IsNumber(max_tokens));
    /* The window is 100000 tokens and the prompt a few hundred. */
    TEST_ASSERT_TRUE(max_tokens->valueint > 90000);
    cJSON_Delete(body);
    free(g_summary_request);
    g_summary_request = NULL;
    free_session_data(&data);
}

void test_compact_to_recent_nothing_older_than_recent(void) {
    SessionData data = make_session_data(10);
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    TEST_ASSERT_EQUAL_INT(COMPACT_SUCCESS_NO_WORK, compact_conversation_to_recent(&data, &config, &result));
    TEST_ASSERT_EQUAL_size_t(10, data.conversation.count);
    free_session_data(&data);
}

void test_compact_to_recent_keeps_tool_call_with_its_results(void) {
    MockAPIServer server;
    MockAPIResponse response = {.response_body = SSE_SUMMARY};
    start_summary_server(&server, &response);

    SessionData data = make_session_data(4);
    point_at_summary_server(&data);
    data.conversation.data[3].has_tool_calls = 1;
    append_tool_message(&data.conversation, "result", "call_1", "read_file");
    for (int i = 0; i < 9; i++) {
        append_conversation_message(&data.conversation, i % 2 ? "user" : "assistant", "later");
    }
    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;

    int rc = compact_conversation_to_recent(&data, &config, &result);
    stop_summary_server(&server);

    TEST_ASSERT_EQUAL_INT(COMPACT_SUCCESS_TRIMMED, rc);
    TEST_ASSERT_EQUAL_INT(3, result.messages_trimmed);
    TEST_ASSERT_EQUAL_STRING("assistant", data.conversation.data[0].role);
    TEST_ASSERT_EQUAL_STRING("tool", data.conversation.data[1].role);
    free_session_data(&data);
}

static int g_summary_calls;

static char *count_summary_call(const char *request_body, void *user_data) {
    (void)request_body; (void)user_data;
    g_summary_calls++;
    return strdup(SSE_SUMMARY);
}

void test_compact_summary_input_bounded_by_target(void) {
    MockAPIServer server;
    MockAPIResponse response = {.callback = count_summary_call};
    start_summary_server(&server, &response);
    g_summary_calls = 0;

    SessionData data = make_session_data(0);
    data.config.context_window = 10000;
    point_at_summary_server(&data);
    char filler[12001];
    memset(filler, 'x', 12000);
    filler[12000] = '\0';
    for (int i = 0; i < 11; i++) {
        append_conversation_message(&data.conversation, i % 2 ? "assistant" : "user", filler);
    }
    CompactionConfig config;
    compaction_config_init(&config);
    config.summarize = 1;
    CompactionResult result;

    int rc = compact_conversation(&data, &config, 3500, &result);
    stop_summary_server(&server);

    TEST_ASSERT_EQUAL_INT(COMPACT_SUCCESS_TRIMMED, rc);
    TEST_ASSERT_EQUAL_INT(1, g_summary_calls);
    TEST_ASSERT_EQUAL_INT(1, result.summarized);
    TEST_ASSERT_EQUAL_INT(1, data.rolling_summary.messages_summarized);
    TEST_ASSERT_TRUE(result.messages_trimmed > 1);
    TEST_ASSERT_EQUAL_STRING("SUMMARY", data.rolling_summary.summary_text);
    free_session_data(&data);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_compaction_config_init);
    RUN_TEST(test_should_background_compact_too_few_messages);
    RUN_TEST(test_should_background_compact_tokens_within_limit);
    RUN_TEST(test_should_background_compact_needs_compaction);
    RUN_TEST(test_cleanup_compaction_result);
    RUN_TEST(test_compact_to_recent_summarizes_and_keeps_recent);
    RUN_TEST(test_compact_to_recent_keeps_messages_when_summary_fails);
    RUN_TEST(test_compact_to_recent_keeps_messages_when_reply_has_only_reasoning);
    RUN_TEST(test_summary_request_uses_session_response_budget);
    RUN_TEST(test_compact_to_recent_nothing_older_than_recent);
    RUN_TEST(test_compact_to_recent_keeps_tool_call_with_its_results);
    RUN_TEST(test_compact_summary_input_bounded_by_target);
    return UNITY_END();
}