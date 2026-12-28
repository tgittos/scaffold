/*
 * Test: iterative_loop cancellation
 *
 * A follow-up round aborted by Ctrl+C must end the turn at once instead of
 * being retried with backoff, which re-printed the cancel notice per attempt.
 */

#include "unity.h"
#include "agent/session.h"
#include "agent/session_configurator.h"
#include "db/hnswlib_wrapper.h"
#include "mock_api_server.h"
#include "util/app_home.h"
#include "util/config.h"
#include "util/interrupt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern void hnswlib_clear_all(void);

static const char SSE_FINAL_TEXT[] =
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"All done.\"}}]}\n\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
    "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}\n\n"
    "data: [DONE]\n\n";

typedef struct {
    int call_count;
} CallScript;

static MockAPIServer g_server;
static MockAPIResponse g_response;
static AgentSession g_session;
static int g_server_running;
static int g_session_live;

/* Simulates Ctrl+C arriving while the follow-up round's request is in flight. */
static char* cancelling_callback(const char* request_body, void* user_data) {
    (void)request_body;
    CallScript* script = (CallScript*)user_data;
    script->call_count++;
    interrupt_handler_trigger();
    return strdup(SSE_FINAL_TEXT);
}

static void start_session(CallScript* script) {
    memset(&g_server, 0, sizeof(g_server));
    memset(&g_response, 0, sizeof(g_response));
    g_server.port = MOCK_SERVER_DEFAULT_PORT;
    g_response.endpoint = "/v1/chat/completions";
    g_response.method = "POST";
    g_response.response_code = 200;
    g_response.callback = cancelling_callback;
    g_response.delay_ms = 300;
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

static int run_tool_workflow(const char* id) {
    ToolCall call = {
        .id = (char*)id,
        .name = "vector_db",
        .arguments = "{\"operation\":\"list_indices\"}",
    };
    return session_execute_tool_workflow(&g_session, &call, 1, "hello", 200);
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

/* Cleanup lives here so a failed assertion cannot leak the server port. */
void tearDown(void) {
    if (g_session_live) { session_cleanup(&g_session); g_session_live = 0; }
    if (g_server_running) { mock_api_server_stop(&g_server); g_server_running = 0; }
    unsetenv("API_URL");
    unsetenv("MODEL");
    interrupt_clear();
    config_cleanup();
    app_home_cleanup();
}

void test_cancelled_followup_round_is_not_retried(void) {
    CallScript script = {0};
    start_session(&script);

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    run_tool_workflow("cancel_followup_1");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;

    TEST_ASSERT_EQUAL_INT(1, script.call_count);
    TEST_ASSERT_TRUE_MESSAGE(elapsed_ms < 1000, "cancelled round was retried with backoff");
    TEST_ASSERT_EQUAL_STRING("tool", last_message()->role);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_cancelled_followup_round_is_not_retried);
    return UNITY_END();
}
