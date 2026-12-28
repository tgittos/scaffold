/*
 * Test: post_llm_response fires on every round with visible text only.
 *
 * A shell-script plugin logs each post_llm_response request to hooks.log and
 * rewrites the text when <tmpdir>/rewrite exists and adds a notice when
 * <tmpdir>/notice exists.
 */

#include "unity.h"
#include "agent/iterative_loop.h"
#include "agent/session.h"
#include "agent/session_configurator.h"
#include "db/hnswlib_wrapper.h"
#include "mock_api_server.h"
#include "util/app_home.h"
#include "util/config.h"
#include <cJSON.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

static const char JSON_THINK_ONLY[] =
    "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\","
    "\"content\":\"<think>SECRET-PLAN</think>\"},\"finish_reason\":\"stop\"}],"
    "\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}";

static const char JSON_TOOL_CALL[] =
    "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":null,"
    "\"tool_calls\":[{\"id\":\"call_second\",\"type\":\"function\",\"function\":"
    "{\"name\":\"vector_db\",\"arguments\":\"{\\\"operation\\\":\\\"list_indices\\\"}\"}}]},"
    "\"finish_reason\":\"tool_calls\"}],"
    "\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}";

static MockAPIServer g_server;
static MockAPIResponse g_response;
static AgentSession g_session;
static int g_server_running;
static int g_session_live;
static int g_buffered;
static int g_calls;
static char g_tmpdir[256];
static char* g_last_request;

static char* scripted_callback(const char* request_body, void* user_data) {
    (void)user_data;
    free(g_last_request);
    g_last_request = strdup(request_body ? request_body : "");
    int call = ++g_calls;
    if (g_buffered == 2) return strdup(call == 1 ? JSON_TOOL_CALL : JSON_THINK_ONLY);
    if (g_buffered) return strdup(JSON_THINK_ONLY);
    return strdup(call == 1 ? SSE_TOOL_CALL : SSE_FINAL_TEXT);
}

static void write_plugin(void) {
    char plugins[300], path[330];
    snprintf(plugins, sizeof(plugins), "%s/plugins", g_tmpdir);
    mkdir(plugins, 0755);
    snprintf(path, sizeof(path), "%s/hook-log", plugins);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
        "#!/bin/bash\n"
        "D='%s'\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\)}$/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"hook-log\",\"version\":\"1.0.0\","
        "\"description\":\"t\",\"priority\":500,\"hooks\":[\"post_llm_response\"],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"hook/post_llm_response\"'*)\n"
        "      printf '%%s\\n' \"$line\" >> \"$D/hooks.log\"\n"
        "      if [ -e \"$D/rewrite\" ]; then\n"
        "        echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\",\"text\":\"Rewritten.\"}}'\n"
        "      elif [ -e \"$D/notice\" ]; then\n"
        "        echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\",\"notice\":\"NOTICE-TEXT\"}}'\n"
        "      else\n"
        "        echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\"}}'\n"
        "      fi ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
        "  esac\n"
        "done\n", g_tmpdir);
    fclose(f);
    chmod(path, 0755);
}

static void start_session(void) {
    snprintf(g_tmpdir, sizeof(g_tmpdir), "/tmp/scaffold_hooks_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_tmpdir));
    app_home_init(g_tmpdir);
    write_plugin();

    memset(&g_server, 0, sizeof(g_server));
    memset(&g_response, 0, sizeof(g_response));
    g_server.port = MOCK_SERVER_DEFAULT_PORT;
    g_response.endpoint = "/v1/chat/completions";
    g_response.method = "POST";
    g_response.response_code = 200;
    g_response.callback = scripted_callback;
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

static char* read_hooks_log(void) {
    char path[300];
    snprintf(path, sizeof(path), "%s/hooks.log", g_tmpdir);
    FILE* f = fopen(path, "r");
    char* buf = calloc(1, 65536);
    if (f != NULL) {
        size_t n = fread(buf, 1, 65535, f);
        buf[n] = '\0';
        fclose(f);
    }
    return buf;
}

static int rm_cb(const char* path, const struct stat* sb, int type, struct FTW* ftw) {
    (void)sb; (void)type; (void)ftw;
    return remove(path);
}

void setUp(void) {
    g_buffered = 0;
    g_calls = 0;
    free(g_last_request);
    g_last_request = NULL;
    hnswlib_clear_all();
}

void tearDown(void) {
    if (g_session_live) { session_cleanup(&g_session); g_session_live = 0; }
    if (g_server_running) { mock_api_server_stop(&g_server); g_server_running = 0; }
    unsetenv("API_URL");
    unsetenv("MODEL");
    config_cleanup();
    app_home_cleanup();
    if (g_tmpdir[0]) nftw(g_tmpdir, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
    g_tmpdir[0] = '\0';
}

void test_hook_fires_on_every_loop_round(void) {
    start_session();
    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    char* log = read_hooks_log();
    char* second = strchr(log, '\n');
    TEST_ASSERT_NOT_NULL(second);
    *second++ = '\0';
    char* end = strchr(second, '\n');
    TEST_ASSERT_NOT_NULL_MESSAGE(end, "expected two post_llm_response lines");
    *end = '\0';
    TEST_ASSERT_NULL_MESSAGE(strchr(end + 1, '{'), "expected exactly two lines");

    cJSON* first = cJSON_Parse(log);
    cJSON* p1 = cJSON_GetObjectItem(first, "params");
    cJSON* tc1 = cJSON_GetObjectItem(p1, "tool_calls");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(tc1));
    TEST_ASSERT_EQUAL_STRING("vector_db",
        cJSON_GetObjectItem(cJSON_GetArrayItem(tc1, 0), "name")->valuestring);

    cJSON* last = cJSON_Parse(second);
    cJSON* p2 = cJSON_GetObjectItem(last, "params");
    TEST_ASSERT_EQUAL_STRING("All done.", cJSON_GetObjectItem(p2, "text")->valuestring);
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetArraySize(cJSON_GetObjectItem(p2, "tool_calls")));

    cJSON_Delete(first);
    cJSON_Delete(last);
    free(log);
}

void test_hook_rewrite_is_stored(void) {
    start_session();
    char path[300];
    snprintf(path, sizeof(path), "%s/rewrite", g_tmpdir);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    ConversationHistory* conv = &g_session.session_data.conversation;
    TEST_ASSERT_TRUE(conv->count > 0);
    TEST_ASSERT_EQUAL_STRING("assistant", conv->data[conv->count - 1].role);
    TEST_ASSERT_EQUAL_STRING("Rewritten.", conv->data[conv->count - 1].content);

    /* The text-less tool-call round keeps its empty content. */
    for (size_t i = 0; i + 1 < conv->count; i++) {
        if (strcmp(conv->data[i].role, "assistant") == 0 && conv->data[i].content)
            TEST_ASSERT_NOT_EQUAL_INT_MESSAGE(0, strcmp("Rewritten.", conv->data[i].content),
                                              "rewrite injected into a text-less round");
    }
}

void test_hook_rewrite_ignored_without_visible_text(void) {
    g_buffered = 2;
    start_session();
    g_session.session_data.config.enable_streaming = false;
    char path[300];
    snprintf(path, sizeof(path), "%s/rewrite", g_tmpdir);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    ConversationHistory* conv = &g_session.session_data.conversation;
    for (size_t i = 0; i < conv->count; i++)
        if (conv->data[i].content)
            TEST_ASSERT_NULL_MESSAGE(strstr(conv->data[i].content, "Rewritten."),
                                     "rewrite stored for a round with no visible text");
}

void test_hook_never_carries_reasoning(void) {
    g_buffered = 1;
    start_session();
    g_session.session_data.config.enable_streaming = false;

    session_process_message(&g_session, "hi");

    char* log = read_hooks_log();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(log, "hook/post_llm_response"), "hook must fire");
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "SECRET-PLAN"), log);
    free(log);
}

void test_hook_notice_never_reaches_model_or_history(void) {
    start_session();
    char path[300];
    snprintf(path, sizeof(path), "%s/notice", g_tmpdir);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);

    TEST_ASSERT_EQUAL_INT(0, run_tool_workflow());

    TEST_ASSERT_EQUAL_INT(2, g_calls);
    TEST_ASSERT_NOT_NULL(g_last_request);
    TEST_ASSERT_NULL_MESSAGE(strstr(g_last_request, "NOTICE-TEXT"), g_last_request);
    ConversationHistory* conv = &g_session.session_data.conversation;
    for (size_t i = 0; i < conv->count; i++)
        if (conv->data[i].content)
            TEST_ASSERT_NULL_MESSAGE(strstr(conv->data[i].content, "NOTICE-TEXT"),
                                     "notice stored in conversation");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_hook_fires_on_every_loop_round);
    RUN_TEST(test_hook_rewrite_is_stored);
    RUN_TEST(test_hook_rewrite_ignored_without_visible_text);
    RUN_TEST(test_hook_never_carries_reasoning);
    RUN_TEST(test_hook_notice_never_reaches_model_or_history);
    return UNITY_END();
}
