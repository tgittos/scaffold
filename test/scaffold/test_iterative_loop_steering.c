/*
 * Test: iterative_loop steering
 *
 * Messages on session->steering_queue enter the conversation as one user
 * message before the next model request, after the current tool batch's
 * results, never between a tool call and its result.
 */

#include "unity.h"
#include "agent/message_queue.h"
#include "agent/session.h"
#include "agent/session_configurator.h"
#include "db/hnswlib_wrapper.h"
#include "mock_api_server.h"
#include "util/app_home.h"
#include "util/config.h"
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

#define MAX_CALLS 4

typedef struct {
    int call_count;
    int tool_rounds;          /* rounds answered with a tool call before the final text */
    int steer_on_call;        /* request number during which "mid" is pushed; 0 = never */
    message_queue_t* queue;
    int saw_mid[MAX_CALLS + 1];
} CallScript;

static MockAPIServer g_server;
static MockAPIResponse g_response;
static AgentSession g_session;
static message_queue_t* g_queue;
static int g_server_running;
static int g_session_live;

static char* scripted_callback(const char* request_body, void* user_data) {
    CallScript* script = (CallScript*)user_data;
    int call = ++script->call_count;
    if (call <= MAX_CALLS) script->saw_mid[call] = strstr(request_body, "mid course") != NULL;
    if (call == script->steer_on_call) message_queue_push(script->queue, "mid course");
    return strdup(call <= script->tool_rounds ? SSE_TOOL_CALL : SSE_FINAL_TEXT);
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

    g_queue = message_queue_create();
    TEST_ASSERT_NOT_NULL(g_queue);
    script->queue = g_queue;
    g_session.steering_queue = g_queue;
}

static int run_tool_workflow(void) {
    ToolCall call = {
        .id = (char*)"call_first",
        .name = (char*)"vector_db",
        .arguments = (char*)"{\"operation\":\"list_indices\"}",
    };
    return session_execute_tool_workflow(&g_session, &call, 1, "hello", 200);
}

static const ConversationMessage* from_end(size_t back) {
    const ConversationHistory* h = &g_session.session_data.conversation;
    TEST_ASSERT_TRUE(h->count > back);
    return &h->data[h->count - 1 - back];
}

void setUp(void) {
    app_home_init(NULL);
    hnswlib_clear_all();
}

void tearDown(void) {
    if (g_session_live) { session_cleanup(&g_session); g_session_live = 0; }
    if (g_server_running) { mock_api_server_stop(&g_server); g_server_running = 0; }
    message_queue_destroy(g_queue);
    g_queue = NULL;
    unsetenv("API_URL");
    unsetenv("MODEL");
    config_cleanup();
    app_home_cleanup();
}

void test_queued_steering_enters_before_next_request_in_order(void) {
    CallScript script = {0};
    start_session(&script);
    message_queue_push(g_queue, "steer one");
    message_queue_push(g_queue, "steer two");

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    TEST_ASSERT_EQUAL_INT(1, script.call_count);
    TEST_ASSERT_EQUAL(0, message_queue_count(g_queue));
    TEST_ASSERT_EQUAL_STRING("assistant", from_end(0)->role);
    TEST_ASSERT_EQUAL_STRING("user", from_end(1)->role);
    TEST_ASSERT_EQUAL_STRING("steer one\n\nsteer two", from_end(1)->content);
    TEST_ASSERT_EQUAL_STRING("tool", from_end(2)->role);
}

void test_steering_during_a_round_waits_for_its_tool_results(void) {
    CallScript script = { .tool_rounds = 1, .steer_on_call = 1 };
    start_session(&script);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    TEST_ASSERT_EQUAL_INT(2, script.call_count);
    TEST_ASSERT_FALSE(script.saw_mid[1]);
    TEST_ASSERT_TRUE(script.saw_mid[2]);
    TEST_ASSERT_EQUAL_STRING("assistant", from_end(0)->role);
    TEST_ASSERT_EQUAL_STRING("All done.", from_end(0)->content);
    TEST_ASSERT_EQUAL_STRING("user", from_end(1)->role);
    TEST_ASSERT_EQUAL_STRING("mid course", from_end(1)->content);
    TEST_ASSERT_EQUAL_STRING("tool", from_end(2)->role);
    TEST_ASSERT_EQUAL_STRING("call_second", from_end(2)->tool_call_id);
    TEST_ASSERT_EQUAL_STRING("assistant", from_end(3)->role);
}

void test_steering_during_the_final_round_stays_queued(void) {
    CallScript script = { .steer_on_call = 1 };
    start_session(&script);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    TEST_ASSERT_EQUAL_INT(1, script.call_count);
    TEST_ASSERT_EQUAL(1, message_queue_count(g_queue));
    TEST_ASSERT_EQUAL_STRING("All done.", from_end(0)->content);
    TEST_ASSERT_EQUAL_STRING("tool", from_end(1)->role);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_queued_steering_enters_before_next_request_in_order);
    RUN_TEST(test_steering_during_a_round_waits_for_its_tool_results);
    RUN_TEST(test_steering_during_the_final_round_stays_queued);
    return UNITY_END();
}
