#include "../unity/unity.h"
#include "mcp/mcp_oauth.h"
#include "mock_mcp_http_server.h"
#include "oauth_test_util.h"
#include <signal.h>

static int g_port;
static char g_url[96];
static MCPServerConfig g_config;
static FakeBrowser g_browser;

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    oauth_test_home_setup("test_mcp_signin");
    g_port = mock_mcp_http_start(MOCK_MCP_OAUTH);
    TEST_ASSERT_TRUE(g_port > 0);
    snprintf(g_url, sizeof(g_url), "http://127.0.0.1:%d/mcp", g_port);
    memset(&g_config, 0, sizeof(g_config));
    g_config.name = "srv";
    g_config.url = g_url;
    g_config.type = MCP_SERVER_HTTP;
    memset(&g_browser, 0, sizeof(g_browser));
}

void tearDown(void) {
    mock_mcp_http_stop();
    oauth_test_home_teardown();
}

static void set_callback(const char *query) {
    snprintf(g_browser.callback_query, sizeof(g_browser.callback_query), "%s", query);
}

void test_sign_in_registers_exchanges_code_and_stores_tokens(void) {
    set_callback("code=abc&state=%STATE%");
    TEST_ASSERT_TRUE(oauth_test_signin(&g_config, &g_browser, 10));
    TEST_ASSERT_EQUAL(1, g_browser.done_count);
    TEST_ASSERT_EQUAL(1, g_browser.open_count);

    TEST_ASSERT_EQUAL(200, g_browser.status);
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "data-status=\"success\""));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "<b>srv</b>"));

    TEST_ASSERT_EQUAL(1, mock_mcp_oauth_hits("/register"));
    const char *token_body = mock_mcp_http_last_body("grant_type=authorization_code");
    TEST_ASSERT_NOT_NULL(token_body);
    TEST_ASSERT_NOT_NULL(strstr(token_body, "code=abc"));
    TEST_ASSERT_NOT_NULL(strstr(token_body, "code_verifier="));
    TEST_ASSERT_NOT_NULL(strstr(token_body, "client_id=dcr-client"));
    char want[96];
    snprintf(want, sizeof(want), "resource=http%%3A%%2F%%2F127.0.0.1%%3A%d%%2Fmcp", g_port);
    TEST_ASSERT_NOT_NULL(strstr(token_body, want));

    char token[OAUTH2_MAX_TOKEN_LEN];
    TEST_ASSERT_TRUE(mcp_oauth_has_tokens(&g_config));
    TEST_ASSERT_EQUAL(0, mcp_oauth_access_token(&g_config, 0, token, sizeof(token)));
    TEST_ASSERT_EQUAL_STRING("access-1", token);
}

void test_registered_client_is_cached_between_sign_ins(void) {
    set_callback("code=abc&state=%STATE%");
    TEST_ASSERT_TRUE(oauth_test_signin(&g_config, &g_browser, 10));
    memset(&g_browser, 0, sizeof(g_browser));
    set_callback("code=def&state=%STATE%");
    TEST_ASSERT_TRUE(oauth_test_signin(&g_config, &g_browser, 10));
    TEST_ASSERT_EQUAL(1, mock_mcp_oauth_hits("/register"));
}

void test_configured_client_skips_registration(void) {
    g_config.oauth_client_id = "pre-registered";
    g_config.oauth_client_secret = "pre-secret";
    set_callback("code=abc&state=%STATE%");
    TEST_ASSERT_TRUE(oauth_test_signin(&g_config, &g_browser, 10));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/register"));
    char v[128];
    oauth_test_param(g_browser.url, "client_id", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("pre-registered", v);
    const char *body = mock_mcp_http_last_body("grant_type=authorization_code");
    TEST_ASSERT_NOT_NULL(strstr(body, "client_id=pre-registered"));
    TEST_ASSERT_NOT_NULL(strstr(body, "client_secret=pre-secret"));
}

void test_state_mismatch_is_refused_and_sign_in_keeps_waiting(void) {
    set_callback("code=abc&state=forged");
    TEST_ASSERT_FALSE(oauth_test_signin(&g_config, &g_browser, 1));
    TEST_ASSERT_EQUAL(400, g_browser.status);
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "data-status=\"error\""));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "state mismatch"));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.done_message, "timed out"));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/token"));
    TEST_ASSERT_FALSE(mcp_oauth_has_tokens(&g_config));
}

void test_issuer_mismatch_is_refused(void) {
    set_callback("code=abc&state=%STATE%&iss=https%3A%2F%2Fevil.test");
    TEST_ASSERT_FALSE(oauth_test_signin(&g_config, &g_browser, 1));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "issuer mismatch"));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/token"));
}

void test_error_parameter_ends_sign_in_and_page_escapes_it(void) {
    set_callback("error=access_denied&error_description=%3Cb%3Eno%3C%2Fb%3E&state=%STATE%");
    TEST_ASSERT_FALSE(oauth_test_signin(&g_config, &g_browser, 10));
    TEST_ASSERT_EQUAL(400, g_browser.status);
    TEST_ASSERT_NOT_NULL(strstr(g_browser.page, "access_denied: &lt;b&gt;no&lt;/b&gt;"));
    TEST_ASSERT_NULL(strstr(g_browser.page, "<b>no</b>"));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.done_message, "access_denied"));
    TEST_ASSERT_EQUAL(0, mock_mcp_oauth_hits("/token"));
}

void test_cancel_closes_the_listener_and_reports_cancelled(void) {
    McpSignInHooks hooks = {
        .on_url = fake_browser_on_url, .on_done = fake_browser_on_done, .ctx = &g_browser, .timeout_s = 60,
    };
    McpSignIn *s = mcp_signin_start(&g_config, &hooks);
    TEST_ASSERT_NOT_NULL(s);
    for (int i = 0; i < 500 && !g_browser.url[0]; i++) usleep(10000);
    TEST_ASSERT_TRUE(g_browser.url[0] != '\0');
    char redirect[128];
    oauth_test_param(g_browser.url, "redirect_uri", redirect, sizeof(redirect));
    mcp_signin_cancel(s);
    for (int i = 0; i < 300 && !mcp_signin_finished(s); i++) usleep(10000);
    TEST_ASSERT_TRUE(mcp_signin_finished(s));
    mcp_signin_free(s);
    TEST_ASSERT_EQUAL(1, g_browser.done_cancelled);
    TEST_ASSERT_EQUAL(0, g_browser.done_ok);
    TEST_ASSERT_FALSE(mcp_oauth_has_tokens(&g_config));
}

void test_server_that_needs_no_sign_in_is_reported(void) {
    mock_mcp_http_set_mode(MOCK_MCP_MODERN);
    TEST_ASSERT_FALSE(oauth_test_signin(&g_config, &g_browser, 5));
    TEST_ASSERT_NOT_NULL(strstr(g_browser.done_message, "did not ask for sign-in"));
    TEST_ASSERT_EQUAL(0, g_browser.open_count);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_sign_in_registers_exchanges_code_and_stores_tokens);
    RUN_TEST(test_registered_client_is_cached_between_sign_ins);
    RUN_TEST(test_configured_client_skips_registration);
    RUN_TEST(test_state_mismatch_is_refused_and_sign_in_keeps_waiting);
    RUN_TEST(test_issuer_mismatch_is_refused);
    RUN_TEST(test_error_parameter_ends_sign_in_and_page_escapes_it);
    RUN_TEST(test_cancel_closes_the_listener_and_reports_cancelled);
    RUN_TEST(test_server_that_needs_no_sign_in_is_reported);
    return UNITY_END();
}
