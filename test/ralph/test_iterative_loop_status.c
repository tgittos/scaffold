/*
 * Test: per-round status line
 *
 * iterative_loop_format_status() builds the "[status] ..." text, and
 * iterative_loop_run() attaches it to the newest message of each round's
 * outgoing request only -- never to conversation history.
 */

#include "unity.h"
#include "agent/iterative_loop.h"
#include "agent/session.h"
#include "network/api_common.h"
#include "agent/session_configurator.h"
#include "db/hnswlib_wrapper.h"
#include "mock_api_server.h"
#include "util/app_home.h"
#include "util/config.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void hnswlib_clear_all(void);

static const char SSE_TOOL_CALL[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_second\","
    "\"type\":\"function\",\"function\":{\"name\":\"vector_db\",\"arguments\":\"\"}}]}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,"
    "\"function\":{\"arguments\":\"{\\\"operation\\\":\\\"list_indices\\\"}\"}}]}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n\n"
    "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}\n\n"
    "data: [DONE]\n\n";

static const char SSE_FINAL_TEXT[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"All done.\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
    "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}\n\n"
    "data: [DONE]\n\n";

#define MAX_CAPTURED 4

typedef struct {
    int call_count;
    char* bodies[MAX_CAPTURED];
} CallScript;

static MockAPIServer g_server;
static MockAPIResponse g_response;
static AgentSession g_session;
static int g_server_running;
static int g_session_live;

static char* scripted_callback(const char* request_body, void* user_data) {
    CallScript* script = (CallScript*)user_data;
    int call = ++script->call_count;
    if (call <= MAX_CAPTURED) script->bodies[call - 1] = strdup(request_body);
    return strdup(call == 1 ? SSE_TOOL_CALL : SSE_FINAL_TEXT);
}

static void free_script(CallScript* script) {
    for (int i = 0; i < MAX_CAPTURED; i++) {
        free(script->bodies[i]);
        script->bodies[i] = NULL;
    }
}

static void start_session(CallScript* script) {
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
}

static int run_tool_workflow(void) {
    ToolCall call = {
        .id = (char*)"call_first",
        .name = (char*)"vector_db",
        .arguments = (char*)"{\"operation\":\"list_indices\"}",
    };
    return session_execute_tool_workflow(&g_session, &call, 1, "hello", 200);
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

/* ---------- iterative_loop_format_status() ---------- */

void test_format_status_normal(void) {
    char* status = iterative_loop_format_status(3, 200, 41200, 200000, 252 /* 4m12s */);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING(
        "[status] iteration 3/200 \xc2\xb7 context 41200/200000 tokens \xc2\xb7 elapsed 4m12s",
        status);
    free(status);
}

void test_format_status_unknown_context_window(void) {
    char* status = iterative_loop_format_status(1, 200, 0, 0, 5);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING("[status] iteration 1/200 \xc2\xb7 elapsed 0m05s", status);
    TEST_ASSERT_NULL_MESSAGE(strstr(status, "/0"),
                             "context_window <= 0 must omit the context segment, not print /0");
    free(status);
}

void test_format_status_negative_context_window(void) {
    char* status = iterative_loop_format_status(1, 200, 0, -1, 5);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_NULL(strstr(status, "context"));
    free(status);
}

void test_format_status_elapsed_over_an_hour(void) {
    char* status = iterative_loop_format_status(10, 200, 1000, 2000, 3722 /* 1h02m02s */);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING(
        "[status] iteration 10/200 \xc2\xb7 context 1000/2000 tokens \xc2\xb7 elapsed 1h02m",
        status);
    free(status);
}

/* ---------- api_common_append_status() ---------- */

void test_append_status_to_string_content(void) {
    const char* payload = "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    char* result = api_common_append_status(payload, "[status] iteration 1/200");
    TEST_ASSERT_NOT_NULL(result);

    cJSON* root = cJSON_Parse(result);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* msg = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "messages"), 0);
    cJSON* content = cJSON_GetObjectItem(msg, "content");
    TEST_ASSERT_EQUAL_STRING("hi\n\n[status] iteration 1/200", content->valuestring);

    cJSON_Delete(root);
    free(result);
}

void test_append_status_to_anthropic_content_array(void) {
    const char* payload =
        "{\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"content\":\"ok\"}]}]}";
    char* result = api_common_append_status(payload, "[status] iteration 1/200");
    TEST_ASSERT_NOT_NULL(result);

    cJSON* root = cJSON_Parse(result);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* msg = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "messages"), 0);
    cJSON* content = cJSON_GetObjectItem(msg, "content");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(content));
    cJSON* block = cJSON_GetArrayItem(content, 1);
    TEST_ASSERT_EQUAL_STRING("text", cJSON_GetObjectItem(block, "type")->valuestring);
    TEST_ASSERT_EQUAL_STRING("[status] iteration 1/200",
                             cJSON_GetObjectItem(block, "text")->valuestring);

    cJSON_Delete(root);
    free(result);
}

void test_append_status_to_codex_function_call_output(void) {
    const char* payload =
        "{\"input\":[{\"type\":\"function_call_output\",\"call_id\":\"c1\",\"output\":\"ok\"}]}";
    char* result = api_common_append_status(payload, "[status] iteration 1/200");
    TEST_ASSERT_NOT_NULL(result);

    cJSON* root = cJSON_Parse(result);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* item = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "input"), 0);
    TEST_ASSERT_EQUAL_STRING("ok\n\n[status] iteration 1/200",
                             cJSON_GetObjectItem(item, "output")->valuestring);

    cJSON_Delete(root);
    free(result);
}

void test_append_status_null_status_leaves_payload_unused(void) {
    const char* payload = "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    TEST_ASSERT_NULL(api_common_append_status(payload, NULL));
    TEST_ASSERT_NULL(api_common_append_status(payload, ""));
}

/* ---------- Attached to the outgoing request, round by round ---------- */

void test_status_line_appears_each_round_and_increments(void) {
    CallScript script = {0};
    start_session(&script);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_NOT_NULL(script.bodies[0]);
    TEST_ASSERT_NOT_NULL(script.bodies[1]);

    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(script.bodies[0], "[status] iteration 1/200"),
                                 "first round must show iteration 1");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(script.bodies[1], "[status] iteration 2/"),
                                 "second round must show iteration 2");

    free_script(&script);
}

void test_status_line_never_stored_in_conversation_history(void) {
    CallScript script = {0};
    start_session(&script);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    const ConversationHistory* h = &g_session.session_data.conversation;
    for (size_t i = 0; i < h->count; i++) {
        TEST_ASSERT_NULL_MESSAGE(strstr(h->data[i].content, "[status]"),
                                 "status line must never be stored in conversation history");
    }

    free_script(&script);
}

/* A configured max_tokens caps every round, not just the first: providers
 * reject output budgets above the model's limit (e.g. 128000), and the
 * remaining context window is usually far larger. */
void test_follow_up_round_uses_configured_max_tokens(void) {
    CallScript script = {0};
    start_session(&script);
    g_session.session_data.config.max_tokens = 4321;

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());
    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, script.call_count);
    TEST_ASSERT_NOT_NULL(script.bodies[0]);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(script.bodies[0], ":4321"), script.bodies[0]);

    free_script(&script);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_format_status_normal);
    RUN_TEST(test_format_status_unknown_context_window);
    RUN_TEST(test_format_status_negative_context_window);
    RUN_TEST(test_format_status_elapsed_over_an_hour);
    RUN_TEST(test_append_status_to_string_content);
    RUN_TEST(test_append_status_to_anthropic_content_array);
    RUN_TEST(test_append_status_to_codex_function_call_output);
    RUN_TEST(test_append_status_null_status_leaves_payload_unused);
    RUN_TEST(test_status_line_appears_each_round_and_increments);
    RUN_TEST(test_status_line_never_stored_in_conversation_history);
    RUN_TEST(test_follow_up_round_uses_configured_max_tokens);
    return UNITY_END();
}
