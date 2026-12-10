#include "../unity/unity.h"
#include "mcp/mcp_client.h"
#include "agent/session.h"
#include "agent/agent.h"
#include "util/app_home.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *g_test_home = "/tmp/test_mcp_client_home";

static void remove_test_home(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", g_test_home);
    unlink(path);
    rmdir(g_test_home);
}

void setUp(void) {
    app_home_cleanup();
    remove_test_home();
    mkdir(g_test_home, 0755);
    app_home_init(g_test_home);
    unlink("test_mcp_config.json");
}

void tearDown(void) {
    unlink("test_mcp_config.json");
    remove_test_home();
    app_home_cleanup();
}

void test_mcp_client_initialization(void) {
    MCPClient client;

    int result = mcp_client_init(&client);
    TEST_ASSERT_EQUAL(0, result);
    TEST_ASSERT_EQUAL(1, client.initialized);
    TEST_ASSERT_EQUAL(0, client.config.servers.count);
    TEST_ASSERT_NOT_NULL(client.config.servers.data);  // Array is initialized, just empty

    mcp_client_cleanup(&client);
}

void test_oauth_keys_are_read_and_expanded(void) {
    setenv("MCP_TEST_SECRET", "s3cret", 1);
    MCPClient client;
    TEST_ASSERT_EQUAL(0, mcp_client_init(&client));
    cJSON* servers = cJSON_Parse(
        "{\"a\":{\"url\":\"https://a.test/mcp\",\"oauth\":{\"clientId\":\"cid\","
        "\"clientSecret\":\"${MCP_TEST_SECRET}\",\"scope\":\"x y\"}},"
        "\"b\":{\"url\":\"https://b.test/mcp\"}}");
    TEST_ASSERT_EQUAL(2, mcp_client_add_servers_json(&client, servers, "test"));
    cJSON_Delete(servers);
    MCPServerConfig* a = &client.config.servers.data[0];
    MCPServerConfig* b = &client.config.servers.data[1];
    TEST_ASSERT_EQUAL_STRING("cid", a->oauth_client_id);
    TEST_ASSERT_EQUAL_STRING("s3cret", a->oauth_client_secret);
    TEST_ASSERT_EQUAL_STRING("x y", a->oauth_scope);
    TEST_ASSERT_NULL(b->oauth_client_id);
    TEST_ASSERT_NULL(b->oauth_client_secret);
    mcp_client_cleanup(&client);
    unsetenv("MCP_TEST_SECRET");
}

void test_mcp_client_loads_hosted_server_config(void) {
    MCPClient client;
    mcp_client_init(&client);
    
    // Create config with hosted MCP server (from our earlier search)
    const char* hosted_config = 
        "{\n"
        "  \"mcpServers\": {\n"
        "    \"fetch_server\": {\n"
        "      \"type\": \"sse\",\n"
        "      \"url\": \"https://remote.mcpservers.org/fetch/mcp\",\n"
        "      \"headers\": {\n"
        "        \"Content-Type\": \"application/json\",\n"
        "        \"Accept\": \"text/event-stream\"\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}";
    
    // Write config to file
    FILE* config_file = fopen("test_mcp_config.json", "w");
    TEST_ASSERT_NOT_NULL(config_file);
    fputs(hosted_config, config_file);
    fclose(config_file);
    
    // Test loading config
    int result = mcp_client_load_config(&client, "test_mcp_config.json");
    TEST_ASSERT_EQUAL(0, result);
    
    // Verify config was parsed correctly
    TEST_ASSERT_EQUAL(1, client.config.servers.count);
    TEST_ASSERT_NOT_NULL(client.config.servers.data);
    TEST_ASSERT_EQUAL_STRING("fetch_server", client.config.servers.data[0].name);
    TEST_ASSERT_EQUAL(MCP_SERVER_SSE, client.config.servers.data[0].type);
    TEST_ASSERT_EQUAL_STRING("https://remote.mcpservers.org/fetch/mcp", client.config.servers.data[0].url);
    TEST_ASSERT_NOT_NULL(client.config.servers.data[0].headers.data);
    TEST_ASSERT_EQUAL(2, client.config.servers.data[0].headers.count);
    // Verify key-value pairs are correctly stored
    TEST_ASSERT_NOT_NULL(client.config.servers.data[0].headers.data[0].key);
    TEST_ASSERT_NOT_NULL(client.config.servers.data[0].headers.data[0].value);

    mcp_client_cleanup(&client);
}

int main(void) {
    UNITY_BEGIN();
    
    RUN_TEST(test_mcp_client_initialization);
    RUN_TEST(test_oauth_keys_are_read_and_expanded);
    RUN_TEST(test_mcp_client_loads_hosted_server_config);
    
    return UNITY_END();
}