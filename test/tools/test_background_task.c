#include "../../test/unity/unity.h"
#include "lib/tools/background_task.h"
#include "lib/tools/messaging_tool.h"
#include "lib/ipc/message_store.h"
#include "services/services.h"
#include "util/app_home.h"
#include "util/config.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static message_store_t* g_store = NULL;
static Services* g_services = NULL;
static ToolRegistry g_registry;

void setUp(void) {
    config_init();
    app_home_init(NULL);
    g_store = message_store_create(NULL);
    g_services = services_create_empty();
    g_services->message_store = g_store;
    messaging_tool_set_agent_id("parent-agent");
    init_tool_registry(&g_registry);
    TEST_ASSERT_EQUAL_INT(0, register_background_task_tools(&g_registry, g_services));
}

void tearDown(void) {
    background_tasks_cleanup();
    cleanup_tool_registry(&g_registry);
    messaging_tool_cleanup();
    g_services->message_store = NULL;
    services_destroy(g_services);
    message_store_destroy(g_store);
    config_cleanup();
    app_home_cleanup();
}

/* Caller frees the returned result text. */
static char* call(int (*exec)(const ToolCall*, ToolResult*), const char* args, int* success) {
    ToolCall tc = {.id = "call-1", .name = "t", .arguments = (char*)args};
    ToolResult r = {0};
    TEST_ASSERT_EQUAL_INT(0, exec(&tc, &r));
    if (success) *success = r.success;
    free(r.tool_call_id);
    return r.result;
}

static int poll_until_finished(void) {
    for (int i = 0; i < 250; i++) {
        int n = background_tasks_poll();
        if (n > 0) return n;
        usleep(20000);
    }
    return 0;
}

/* The single message sent to the parent, or NULL; caller frees. */
static char* take_message(void) {
    size_t count = 0;
    DirectMessage** msgs = message_receive_direct(g_store, "parent-agent", 10, &count);
    char* content = (count == 1 && msgs[0]->content) ? strdup(msgs[0]->content) : NULL;
    direct_message_free_list(msgs, count);
    return content;
}

void test_completion_message_reports_exit_code_and_tail(void) {
    int ok = 0;
    char* res = call(execute_shell_background_tool_call,
                     "{\"command\": \"printf 'one\\\\ntwo\\\\n'; exit 3\"}", &ok);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, ok, res);
    TEST_ASSERT_NOT_NULL(strstr(res, "\"task_id\":\"task-"));
    TEST_ASSERT_NOT_NULL(strstr(res, ".log\""));
    free(res);
    TEST_ASSERT_EQUAL_INT(1, poll_until_finished());
    TEST_ASSERT_EQUAL_INT(0, background_tasks_poll());
    char* msg = take_message();
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_NOT_NULL(strstr(msg, "\"type\":\"task_completion\""));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(msg, "\"exit_code\":3"), msg);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(msg, "\"tail\":\"one\\ntwo\""), msg);
    free(msg);
}

void test_runs_in_working_dir(void) {
    int ok = 0;
    char* res = call(execute_shell_background_tool_call, "{\"command\": \"pwd\", \"working_dir\": \"/\"}", &ok);
    TEST_ASSERT_EQUAL_INT(1, ok);
    free(res);
    TEST_ASSERT_EQUAL_INT(1, poll_until_finished());
    char* msg = take_message();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(msg, "\"tail\":\"/\""), msg);
    TEST_ASSERT_NOT_NULL(strstr(msg, "\"exit_code\":0"));
    free(msg);
}

void test_missing_working_dir_exits_127(void) {
    char* res = call(execute_shell_background_tool_call,
                     "{\"command\": \"true\", \"working_dir\": \"/no/such/dir\"}", NULL);
    free(res);
    TEST_ASSERT_EQUAL_INT(1, poll_until_finished());
    char* msg = take_message();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(msg, "\"exit_code\":127"), msg);
    free(msg);
}

void test_non_utf8_output_is_sanitized(void) {
    char* res = call(execute_shell_background_tool_call, "{\"command\": \"printf 'a\\\\370b'\"}", NULL);
    free(res);
    TEST_ASSERT_EQUAL_INT(1, poll_until_finished());
    char* msg = take_message();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(msg, "\"tail\":\"a?b\""), msg);
    free(msg);
}

void test_task_stop_kills_without_notifying(void) {
    char* res = call(execute_shell_background_tool_call, "{\"command\": \"echo started; sleep 30\"}", NULL);
    char* id = strstr(res, "task-");
    TEST_ASSERT_NOT_NULL(id);
    char args[64];
    snprintf(args, sizeof(args), "{\"task_id\": \"%.*s\"}", (int)strcspn(id, "\""), id);
    free(res);
    usleep(200000);

    int ok = 0;
    char* stopped = call(execute_task_stop_tool_call, args, &ok);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, ok, stopped);
    TEST_ASSERT_NOT_NULL(strstr(stopped, "\"status\":\"stopped\""));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(stopped, "started"), stopped);
    free(stopped);
    TEST_ASSERT_EQUAL_INT(0, background_tasks_poll());
    int again = 1;
    free(call(execute_task_stop_tool_call, args, &again));
    TEST_ASSERT_EQUAL_INT(0, again);
    TEST_ASSERT_NULL(take_message());
}

void test_task_stop_unknown_id_fails(void) {
    int ok = 1;
    char* res = call(execute_task_stop_tool_call, "{\"task_id\": \"task-999\"}", &ok);
    TEST_ASSERT_EQUAL_INT(0, ok);
    free(res);
}

void test_missing_command_fails(void) {
    int ok = 1;
    char* res = call(execute_shell_background_tool_call, "{}", &ok);
    TEST_ASSERT_EQUAL_INT(0, ok);
    free(res);
}

void test_cleanup_kills_running_tasks(void) {
    char* res = call(execute_shell_background_tool_call, "{\"command\": \"sleep 30\"}", NULL);
    free(res);
    background_tasks_cleanup();
    TEST_ASSERT_EQUAL_INT(0, background_tasks_poll());
    int ok = 1;
    free(call(execute_task_stop_tool_call, "{\"task_id\": \"task-1\"}", &ok));
    TEST_ASSERT_EQUAL_INT(0, ok);
    TEST_ASSERT_NULL(take_message());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_completion_message_reports_exit_code_and_tail);
    RUN_TEST(test_runs_in_working_dir);
    RUN_TEST(test_missing_working_dir_exits_127);
    RUN_TEST(test_non_utf8_output_is_sanitized);
    RUN_TEST(test_task_stop_kills_without_notifying);
    RUN_TEST(test_task_stop_unknown_id_fails);
    RUN_TEST(test_missing_command_fails);
    RUN_TEST(test_cleanup_kills_running_tasks);
    return UNITY_END();
}
