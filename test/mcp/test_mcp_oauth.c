#include "../unity/unity.h"
#include "mcp/mcp_oauth.h"
#include "mock_mcp_http_server.h"
#include "oauth_test_util.h"
#include <signal.h>

static int g_port;

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    oauth_test_home_setup("test_mcp_oauth");
    g_port = mock_mcp_http_start(MOCK_MCP_OAUTH);
    TEST_ASSERT_TRUE(g_port > 0);
}

void tearDown(void) {
    mock_mcp_http_stop();
    oauth_test_home_teardown();
}

static void server_url(char *out, size_t n, const char *path) {
    snprintf(out, n, "http://127.0.0.1:%d%s", g_port, path);
}

void test_parse_challenge_reads_bearer_params(void) {
    MCPAuthChallenge c;
    const char *raw = "HTTP/1.1 401 Unauthorized\r\nContent-Type: text/plain\r\n"
                      "www-authenticate: Bearer realm=\"mcp\", error=\"insufficient_scope\", "
                      "scope=\"a b\", resource_metadata=\"https://x.test/.well-known/oauth-protected-resource\"\r\n\r\n";
    TEST_ASSERT_EQUAL(0, mcp_oauth_parse_challenge(raw, &c));
    TEST_ASSERT_EQUAL_STRING("https://x.test/.well-known/oauth-protected-resource", c.resource_metadata);
    TEST_ASSERT_EQUAL_STRING("a b", c.scope);
    TEST_ASSERT_EQUAL_STRING("insufficient_scope", c.error);
}

void test_parse_challenge_ignores_other_schemes_and_missing_header(void) {
    MCPAuthChallenge c;
    TEST_ASSERT_EQUAL(-1, mcp_oauth_parse_challenge("WWW-Authenticate: Basic realm=\"x\"\r\n", &c));
    TEST_ASSERT_EQUAL(-1, mcp_oauth_parse_challenge("Content-Type: text/plain\r\n", &c));
    TEST_ASSERT_EQUAL(-1, mcp_oauth_parse_challenge(NULL, &c));
}

void test_canonical_resource(void) {
    char out[128];
    TEST_ASSERT_EQUAL(0, mcp_oauth_canonical_resource("HTTP://Example.COM:8080/mcp/#frag", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://example.com:8080/mcp", out);
    TEST_ASSERT_EQUAL(0, mcp_oauth_canonical_resource("https://Example.com/", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("https://example.com", out);
    TEST_ASSERT_EQUAL(-1, mcp_oauth_canonical_resource("not a url", out, sizeof(out)));
}

void test_discover_follows_challenge_to_authorization_server(void) {
    char url[128], header[512], meta_url[160];
    server_url(url, sizeof(url), "/mcp");
    server_url(meta_url, sizeof(meta_url), "/.well-known/oauth-protected-resource");
    snprintf(header, sizeof(header),
             "WWW-Authenticate: Bearer resource_metadata=\"%s\", scope=\"mcp.read\"\r\n", meta_url);
    MCPAuthChallenge c;
    TEST_ASSERT_EQUAL(0, mcp_oauth_parse_challenge(header, &c));

    MCPOAuthMeta m;
    char err[128] = "";
    TEST_ASSERT_EQUAL_MESSAGE(0, mcp_oauth_discover(url, &c, NULL, &m, err, sizeof(err)), err);
    char base[64];
    server_url(base, sizeof(base), "");
    TEST_ASSERT_EQUAL_STRING(url, m.resource);
    TEST_ASSERT_EQUAL_STRING(base, m.issuer);
    TEST_ASSERT_NOT_NULL(strstr(m.authorization_endpoint, "/authorize"));
    TEST_ASSERT_NOT_NULL(strstr(m.token_endpoint, "/token"));
    TEST_ASSERT_NOT_NULL(strstr(m.registration_endpoint, "/register"));
    TEST_ASSERT_EQUAL_STRING("mcp.read", m.scope);
}

void test_discover_falls_back_to_well_known_and_metadata_scopes(void) {
    char url[128];
    server_url(url, sizeof(url), "/mcp");
    MCPAuthChallenge none = {0};
    MCPOAuthMeta m;
    TEST_ASSERT_EQUAL(0, mcp_oauth_discover(url, &none, NULL, &m, NULL, 0));
    TEST_ASSERT_EQUAL_STRING("mcp.read mcp.write", m.scope);
    TEST_ASSERT_EQUAL(0, mcp_oauth_discover(url, &none, "custom.scope", &m, NULL, 0));
    TEST_ASSERT_EQUAL_STRING("custom.scope", m.scope);
}

void test_discover_rejects_metadata_for_another_resource(void) {
    char url[128], err[128] = "";
    server_url(url, sizeof(url), "/other");
    MCPAuthChallenge none = {0};
    MCPOAuthMeta m;
    TEST_ASSERT_EQUAL(-1, mcp_oauth_discover(url, &none, NULL, &m, err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "different resource"));
}

void test_register_client_posts_native_public_client(void) {
    char url[128];
    server_url(url, sizeof(url), "/mcp");
    MCPAuthChallenge none = {0};
    MCPOAuthMeta m;
    TEST_ASSERT_EQUAL(0, mcp_oauth_discover(url, &none, NULL, &m, NULL, 0));

    MCPOAuthClient client;
    char err[128] = "";
    TEST_ASSERT_EQUAL_MESSAGE(0, mcp_oauth_register_client(&m, "http://127.0.0.1:4321/callback", &client, err, sizeof(err)), err);
    TEST_ASSERT_EQUAL_STRING("dcr-client", client.client_id);
    TEST_ASSERT_EQUAL_STRING("dcr-secret", client.client_secret);

    const char *body = mock_mcp_http_last_body("redirect_uris");
    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_NOT_NULL(strstr(body, "\"redirect_uris\":[\"http://127.0.0.1:4321/callback\"]"));
    TEST_ASSERT_NOT_NULL(strstr(body, "\"application_type\":\"native\""));
    TEST_ASSERT_NOT_NULL(strstr(body, "\"token_endpoint_auth_method\":\"none\""));
    TEST_ASSERT_NOT_NULL(strstr(body, "\"grant_types\":[\"authorization_code\",\"refresh_token\"]"));
}

void test_register_client_without_endpoint_points_at_config(void) {
    MCPOAuthMeta m = {0};
    MCPOAuthClient client;
    char err[160] = "";
    TEST_ASSERT_EQUAL(-1, mcp_oauth_register_client(&m, "http://127.0.0.1:1/callback", &client, err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "oauth.clientId"));
}

void test_binding_round_trips_and_is_encrypted_at_rest(void) {
    oauth2_store_t *store = mcp_oauth_open_store(NULL);
    TEST_ASSERT_NOT_NULL(store);
    MCPOAuthBinding in = {0};
    snprintf(in.issuer, sizeof(in.issuer), "https://as.test");
    snprintf(in.token_endpoint, sizeof(in.token_endpoint), "https://as.test/token");
    snprintf(in.client.client_id, sizeof(in.client.client_id), "cid");
    snprintf(in.client.client_secret, sizeof(in.client.client_secret), "very-secret-value");
    in.registered = 1;
    TEST_ASSERT_EQUAL(0, mcp_oauth_binding_save(store, "https://mcp.test/mcp", &in));

    MCPOAuthBinding out;
    TEST_ASSERT_EQUAL(0, mcp_oauth_binding_load(store, "https://mcp.test/mcp", &out));
    TEST_ASSERT_EQUAL_STRING("https://as.test", out.issuer);
    TEST_ASSERT_EQUAL_STRING("cid", out.client.client_id);
    TEST_ASSERT_EQUAL_STRING("very-secret-value", out.client.client_secret);
    TEST_ASSERT_EQUAL(1, out.registered);
    TEST_ASSERT_EQUAL(-1, mcp_oauth_binding_load(store, "https://other.test/mcp", &out));
    oauth2_store_destroy(store);

    char path[128];
    snprintf(path, sizeof(path), "%s/oauth2.db", g_oauth_home);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    char *raw = calloc(1, 1 << 20);
    size_t n = fread(raw, 1, (1 << 20) - 1, f);
    fclose(f);
    int leaked = 0;
    for (size_t i = 0; i + 17 <= n; i++) {
        if (memcmp(raw + i, "very-secret-value", 17) == 0) leaked = 1;
    }
    free(raw);
    TEST_ASSERT_FALSE(leaked);
}

void test_authorization_url_carries_pkce_state_and_resource(void) {
    char url[128];
    server_url(url, sizeof(url), "/mcp");
    MCPAuthChallenge none = {0};
    MCPOAuthMeta m;
    TEST_ASSERT_EQUAL(0, mcp_oauth_discover(url, &none, NULL, &m, NULL, 0));
    MCPOAuthClient client = {0};
    snprintf(client.client_id, sizeof(client.client_id), "dcr-client");

    oauth2_store_t *store = mcp_oauth_open_store("http://127.0.0.1:4321/callback");
    OAuth2AuthRequest req;
    TEST_ASSERT_EQUAL(OAUTH2_OK, mcp_oauth_begin_auth(store, &m, &client, "mcp.read", &req));
    oauth2_store_destroy(store);

    char v[512];
    TEST_ASSERT_EQUAL(0, strncmp(req.auth_url, m.authorization_endpoint, strlen(m.authorization_endpoint)));
    oauth_test_param(req.auth_url, "response_type", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("code", v);
    oauth_test_param(req.auth_url, "client_id", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("dcr-client", v);
    oauth_test_param(req.auth_url, "redirect_uri", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("http://127.0.0.1:4321/callback", v);
    oauth_test_param(req.auth_url, "code_challenge_method", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("S256", v);
    oauth_test_param(req.auth_url, "code_challenge", v, sizeof(v));
    TEST_ASSERT_TRUE(strlen(v) >= 43);
    oauth_test_param(req.auth_url, "state", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING(req.state, v);
    TEST_ASSERT_TRUE(strlen(v) >= 16);
    oauth_test_param(req.auth_url, "resource", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING(url, v);
    oauth_test_param(req.auth_url, "scope", v, sizeof(v));
    TEST_ASSERT_EQUAL_STRING("mcp.read", v);
}

void test_render_page_fills_placeholders_with_escaped_values(void) {
    char *page = mcp_oauth_render_page(0, "<b>srv</b>&\"x\"", "denied <script>alert('x')</script>");
    TEST_ASSERT_NOT_NULL(page);
    TEST_ASSERT_NOT_NULL(strstr(page, "data-status=\"error\""));
    TEST_ASSERT_NOT_NULL(strstr(page, "&lt;b&gt;srv&lt;/b&gt;&amp;&quot;x&quot;"));
    TEST_ASSERT_NOT_NULL(strstr(page, "denied &lt;script&gt;alert(&#39;x&#39;)&lt;/script&gt;"));
    TEST_ASSERT_NULL(strstr(page, "<b>srv"));
    TEST_ASSERT_NULL(strstr(page, "{{"));
    free(page);

    page = mcp_oauth_render_page(1, "srv", "");
    TEST_ASSERT_NOT_NULL(strstr(page, "data-status=\"success\""));
    free(page);
}

void test_scope_union_keeps_order_without_duplicates(void) {
    char out[64];
    mcp_oauth_scope_union("a b", "b c  a d", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("a b c d", out);
    mcp_oauth_scope_union("", NULL, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("", out);
}

void test_scope_union_allows_aliased_output(void) {
    char out[64] = "a b";
    mcp_oauth_scope_union(out, "b c", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("a b c", out);
    mcp_oauth_scope_union("x", out, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("x a b c", out);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_parse_challenge_reads_bearer_params);
    RUN_TEST(test_parse_challenge_ignores_other_schemes_and_missing_header);
    RUN_TEST(test_canonical_resource);
    RUN_TEST(test_discover_follows_challenge_to_authorization_server);
    RUN_TEST(test_discover_falls_back_to_well_known_and_metadata_scopes);
    RUN_TEST(test_discover_rejects_metadata_for_another_resource);
    RUN_TEST(test_register_client_posts_native_public_client);
    RUN_TEST(test_register_client_without_endpoint_points_at_config);
    RUN_TEST(test_binding_round_trips_and_is_encrypted_at_rest);
    RUN_TEST(test_authorization_url_carries_pkce_state_and_resource);
    RUN_TEST(test_render_page_fills_placeholders_with_escaped_values);
    RUN_TEST(test_scope_union_keeps_order_without_duplicates);
    RUN_TEST(test_scope_union_allows_aliased_output);
    return UNITY_END();
}
