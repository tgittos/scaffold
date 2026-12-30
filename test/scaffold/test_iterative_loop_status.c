/*
 * Test: near-limit harness notice
 *
 * iterative_loop_format_status() builds the "[harness notice] ..." text only
 * near the iteration cap or the context window, and iterative_loop_run()
 * attaches it to that round's outgoing request only.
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

void test_format_status_null_far_from_limits(void) {
    TEST_ASSERT_NULL(iterative_loop_format_status(3, 200, 41200, 200000));
    TEST_ASSERT_NULL(iterative_loop_format_status(179, 200, 159999, 200000));
}

void test_format_status_in_last_tenth_of_iterations(void) {
    char* status = iterative_loop_format_status(180, 200, 1000, 200000);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING(
        "[harness notice] iteration 180/200 \xc2\xb7 context 1000/200000 tokens", status);
    free(status);
}

void test_format_status_at_eighty_percent_context(void) {
    char* status = iterative_loop_format_status(3, 200, 160000, 200000);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING(
        "[harness notice] iteration 3/200 \xc2\xb7 context 160000/200000 tokens", status);
    free(status);
}

void test_format_status_unknown_context_window(void) {
    TEST_ASSERT_NULL(iterative_loop_format_status(1, 200, 5000, 0));
    TEST_ASSERT_NULL(iterative_loop_format_status(1, 200, 5000, -1));

    char* status = iterative_loop_format_status(190, 200, 5000, 0);
    TEST_ASSERT_NOT_NULL(status);
    TEST_ASSERT_EQUAL_STRING("[harness notice] iteration 190/200", status);
    free(status);
}

/* ---------- api_common_append_status() ---------- */

#define NOTICE "[harness notice] iteration 180/200"

void test_append_status_to_user_string_content(void) {
    const char* payload = "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    char* result = api_common_append_status(payload, NOTICE);
    TEST_ASSERT_NOT_NULL(result);

    cJSON* root = cJSON_Parse(result);
    cJSON* messages = cJSON_GetObjectItem(root, "messages");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(messages));
    cJSON* msg = cJSON_GetArrayItem(messages, 0);
    TEST_ASSERT_EQUAL_STRING("hi\n\n" NOTICE, cJSON_GetObjectItem(msg, "content")->valuestring);

    cJSON_Delete(root);
    free(result);
}

void test_append_status_to_anthropic_content_array(void) {
    const char* payload =
        "{\"messages\":[{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"content\":\"ok\"}]}]}";
    char* result = api_common_append_status(payload, NOTICE);
    TEST_ASSERT_NOT_NULL(result);

    cJSON* root = cJSON_Parse(result);
    cJSON* msg = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "messages"), 0);
    cJSON* content = cJSON_GetObjectItem(msg, "content");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(content));
    TEST_ASSERT_EQUAL_STRING("ok", cJSON_GetObjectItem(cJSON_GetArrayItem(content, 0),
                                                       "content")->valuestring);
    cJSON* block = cJSON_GetArrayItem(content, 1);
    TEST_ASSERT_EQUAL_STRING("text", cJSON_GetObjectItem(block, "type")->valuestring);
    TEST_ASSERT_EQUAL_STRING(NOTICE, cJSON_GetObjectItem(block, "text")->valuestring);

    cJSON_Delete(root);
    free(result);
}

static void assert_trailing_user_message(const char* result, const char* key) {
    cJSON* root = cJSON_Parse(result);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* items = cJSON_GetObjectItem(root, key);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(items));
    cJSON* added = cJSON_GetArrayItem(items, 1);
    TEST_ASSERT_EQUAL_STRING("user", cJSON_GetObjectItem(added, "role")->valuestring);
    TEST_ASSERT_EQUAL_STRING(NOTICE, cJSON_GetObjectItem(added, "content")->valuestring);
    cJSON_Delete(root);
}

void test_append_status_after_openai_tool_message(void) {
    const char* payload =
        "{\"messages\":[{\"role\":\"tool\",\"tool_call_id\":\"c1\",\"content\":\"ok\"}]}";
    char* result = api_common_append_status(payload, NOTICE);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result, "\"content\":\"ok\""),
                                 "tool output must be left unchanged");
    assert_trailing_user_message(result, "messages");
    free(result);
}

void test_append_status_after_codex_function_call_output(void) {
    const char* payload =
        "{\"input\":[{\"type\":\"function_call_output\",\"call_id\":\"c1\",\"output\":\"ok\"}]}";
    char* result = api_common_append_status(payload, NOTICE);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result, "\"output\":\"ok\""),
                                 "tool output must be left unchanged");
    assert_trailing_user_message(result, "input");
    free(result);
}

void test_append_status_null_status_leaves_payload_unused(void) {
    const char* payload = "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
    TEST_ASSERT_NULL(api_common_append_status(payload, NULL));
    TEST_ASSERT_NULL(api_common_append_status(payload, ""));
}

/* ---------- Attached to the outgoing request, round by round ---------- */

/* The system prompt can quote the notice format (AGENTS.md), so only the
 * conversation messages are searched. */
static int conversation_has_notice(const char* body) {
    cJSON* root = cJSON_Parse(body);
    int found = 0;
    cJSON* msg;
    cJSON_ArrayForEach(msg, cJSON_GetObjectItem(root, "messages")) {
        cJSON* role = cJSON_GetObjectItem(msg, "role");
        if (cJSON_IsString(role) && strcmp(role->valuestring, "system") == 0) continue;
        char* text = cJSON_PrintUnformatted(msg);
        if (text != NULL && strstr(text, "[harness notice]") != NULL) found = 1;
        free(text);
    }
    cJSON_Delete(root);
    return found;
}

void test_no_notice_on_rounds_far_from_limits(void) {
    CallScript script = {0};
    start_session(&script);

    int rc = run_tool_workflow();
    int count = script.call_count;
    int found = 0;
    for (int i = 0; i < count && i < MAX_CAPTURED; i++) {
        if (script.bodies[i] != NULL && conversation_has_notice(script.bodies[i])) found = 1;
    }
    free_script(&script);

    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(2, count);
    TEST_ASSERT_FALSE_MESSAGE(found, "ordinary rounds must carry no harness notice");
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
    RUN_TEST(test_format_status_null_far_from_limits);
    RUN_TEST(test_format_status_in_last_tenth_of_iterations);
    RUN_TEST(test_format_status_at_eighty_percent_context);
    RUN_TEST(test_format_status_unknown_context_window);
    RUN_TEST(test_append_status_to_user_string_content);
    RUN_TEST(test_append_status_to_anthropic_content_array);
    RUN_TEST(test_append_status_after_openai_tool_message);
    RUN_TEST(test_append_status_after_codex_function_call_output);
    RUN_TEST(test_append_status_null_status_leaves_payload_unused);
    RUN_TEST(test_no_notice_on_rounds_far_from_limits);
    RUN_TEST(test_follow_up_round_uses_configured_max_tokens);
    return UNITY_END();
}
