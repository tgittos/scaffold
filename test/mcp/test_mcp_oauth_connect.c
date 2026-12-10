#include "../unity/unity.h"
#include "mcp/mcp_client.h"
#include "mcp/mcp_oauth.h"
#include "mock_mcp_http_server.h"
#include "oauth_test_util.h"
#include <signal.h>

static int g_port;
static char g_config_path[96];
static MCPClient g_client;
static FakeBrowser g_browser;

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    oauth_test_home_setup("test_mcp_oauth_connect");
    g_port = mock_mcp_http_start(MOCK_MCP_OAUTH);
    TEST_ASSERT_TRUE(g_port > 0);
    memset(&g_browser, 0, sizeof(g_browser));
    snprintf(g_config_path, sizeof(g_config_path), "%s/config.json", g_oauth_home);
    char json[256];
    snprintf(json, sizeof(json), "{\"mcpServers\":{\"srv\":{\"url\":\"http://127.0.0.1:%d/mcp\"}}}", g_port);
    FILE *f = fopen(g_config_path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(json, f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, mcp_client_init(&g_client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&g_client, g_config_path));
}

void tearDown(void) {
    mcp_client_cleanup(&g_client);
    mock_mcp_http_stop();
    oauth_test_home_teardown();
}

static int g_mcp_hits_before;

static void sign_in(void) {
    snprintf(g_browser.callback_query, sizeof(g_browser.callback_query), "code=abc&state=%%STATE%%");
    TEST_ASSERT_TRUE(oauth_test_signin(&g_client.config.servers.data[0], &g_browser, 10));
    g_mcp_hits_before = mock_mcp_oauth_hits("/mcp");
}

static MCPServerInfo status_of_srv(void) {
    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&g_client, &n);
    TEST_ASSERT_EQUAL(1, n);
    MCPServerInfo info = infos[0];
    free(infos);
    return info;
}

void test_connect_without_token_needs_sign_in_and_never_opens_a_browser(void) {
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    MCPServerInfo s = status_of_srv();
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, s.status);
    TEST_ASSERT_EQUAL_STRING("needs sign-in (run scaffold and use /mcp)", s.reason);
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/register"));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/token"));
}

void test_interactive_run_names_no_command_in_the_reason(void) {
    g_client.sign_in_available = 1;
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    TEST_ASSERT_EQUAL_STRING("needs sign-in", status_of_srv().reason);
}

void test_stored_token_is_sent_at_connect(void) {
    sign_in();
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    MCPServerInfo s = status_of_srv();
    TEST_ASSERT_EQUAL(MCP_STATUS_CONNECTED, s.status);
    TEST_ASSERT_EQUAL(1, s.tool_count);
    const char *headers = mock_mcp_http_last_headers("tools/list");
    TEST_ASSERT_NOT_NULL(headers);
    TEST_ASSERT_NOT_NULL(strstr(headers, "Authorization: Bearer access-1"));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/authorize"));
}

void test_401_with_refresh_token_refreshes_once_and_retries(void) {
    sign_in();
    mock_mcp_oauth_set_valid_token("access-2");
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    TEST_ASSERT_EQUAL(MCP_STATUS_CONNECTED, status_of_srv().status);
    TEST_ASSERT_EQUAL(2, mock_mcp_oauth_hits("/token"));
    TEST_ASSERT_NOT_NULL(mock_mcp_http_last_body("refresh_token=refresh-1"));
    TEST_ASSERT_NOT_NULL(strstr(mock_mcp_http_last_body("grant_type=refresh_token"), "resource="));

    char token[OAUTH2_MAX_TOKEN_LEN];
    TEST_ASSERT_EQUAL(0, mcp_oauth_access_token(&g_client.config.servers.data[0], 0, token, sizeof(token)));
    TEST_ASSERT_EQUAL_STRING("access-2", token);
}

void test_expired_refresh_token_leaves_server_needing_sign_in_without_looping(void) {
    sign_in();
    mock_mcp_oauth_set_valid_token("nothing-matches");
    mock_mcp_oauth_set_refresh_enabled(0);
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    MCPServerInfo s = status_of_srv();
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, s.status);
    TEST_ASSERT_EQUAL(2, mock_mcp_oauth_hits("/token"));
    TEST_ASSERT_EQUAL(g_mcp_hits_before + 1, mock_mcp_oauth_hits("/mcp"));
}

void test_insufficient_scope_marks_server_for_sign_in_without_retrying(void) {
    sign_in();
    mock_mcp_oauth_set_forbidden(1);
    g_client.sign_in_available = 1;
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    MCPServerInfo s = status_of_srv();
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, s.status);
    TEST_ASSERT_EQUAL_STRING("needs additional permissions", s.reason);
    TEST_ASSERT_EQUAL_STRING("mcp.write", s.auth_scope);
    TEST_ASSERT_EQUAL(1, mock_mcp_oauth_hits("/token"));
    TEST_ASSERT_EQUAL(g_mcp_hits_before + 1, mock_mcp_oauth_hits("/mcp"));
}

void test_tool_call_refused_after_connect_returns_to_needs_sign_in(void) {
    sign_in();
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    mock_mcp_oauth_set_forbidden(1);
    ToolCall call = { .id = "c1", .name = "mcp_srv_echo", .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL(0, mcp_client_execute_tool(&g_client, &call, &result));
    TEST_ASSERT_EQUAL(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "needs authorization"));
    free(result.result);
    free(result.tool_call_id);
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, status_of_srv().status);
}

void test_reconnect_after_sign_in_registers_tools_without_restart(void) {
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, status_of_srv().status);
    ToolRegistry registry;
    init_tool_registry(&registry);
    TEST_ASSERT_EQUAL(0, mcp_client_register_tools(&g_client, &registry));
    size_t before = registry.functions.count;

    sign_in();
    TEST_ASSERT_EQUAL(0, mcp_client_reconnect_server(&g_client, "srv"));
    TEST_ASSERT_EQUAL(MCP_STATUS_CONNECTED, status_of_srv().status);
    TEST_ASSERT_EQUAL(0, mcp_client_register_tools(&g_client, &registry));
    TEST_ASSERT_EQUAL(before + 1, registry.functions.count);
    cleanup_tool_registry(&registry);
}

void test_sign_out_deletes_tokens_and_disconnects(void) {
    sign_in();
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    TEST_ASSERT_EQUAL(MCP_STATUS_CONNECTED, status_of_srv().status);
    TEST_ASSERT_TRUE(mcp_oauth_has_tokens(&g_client.config.servers.data[0]));

    TEST_ASSERT_EQUAL(0, mcp_client_sign_out(&g_client, "srv"));
    TEST_ASSERT_FALSE(mcp_oauth_has_tokens(&g_client.config.servers.data[0]));
    TEST_ASSERT_EQUAL(MCP_STATUS_NEEDS_AUTH, status_of_srv().status);
    TEST_ASSERT_EQUAL(-1, mcp_client_sign_out(&g_client, "nope"));
}

void test_configured_authorization_header_is_left_alone(void) {
    sign_in();
    char json[320];
    snprintf(json, sizeof(json),
             "{\"mcpServers\":{\"srv\":{\"url\":\"http://127.0.0.1:%d/mcp\",\"headers\":{\"Authorization\":\"Bearer access-1\"}}}}",
             g_port);
    mcp_client_cleanup(&g_client);
    FILE *f = fopen(g_config_path, "w");
    fputs(json, f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, mcp_client_init(&g_client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&g_client, g_config_path));
    mock_mcp_oauth_set_valid_token("access-1");
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_client));
    TEST_ASSERT_EQUAL(MCP_STATUS_CONNECTED, status_of_srv().status);
    const char *headers = mock_mcp_http_last_headers("tools/list");
    const char *first = strstr(headers, "Authorization: Bearer");
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NULL(strstr(first + 1, "Authorization: Bearer"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_connect_without_token_needs_sign_in_and_never_opens_a_browser);
    RUN_TEST(test_interactive_run_names_no_command_in_the_reason);
    RUN_TEST(test_stored_token_is_sent_at_connect);
    RUN_TEST(test_401_with_refresh_token_refreshes_once_and_retries);
    RUN_TEST(test_expired_refresh_token_leaves_server_needing_sign_in_without_looping);
    RUN_TEST(test_insufficient_scope_marks_server_for_sign_in_without_retrying);
    RUN_TEST(test_tool_call_refused_after_connect_returns_to_needs_sign_in);
    RUN_TEST(test_reconnect_after_sign_in_registers_tools_without_restart);
    RUN_TEST(test_sign_out_deletes_tokens_and_disconnects);
    RUN_TEST(test_configured_authorization_header_is_left_alone);
    return UNITY_END();
}
