#include "../unity/unity.h"
#include "mcp/mcp_client.h"
#include "mock_mcp_http_server.h"
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *g_config_path = "/tmp/test_mcp_negotiation_config.json";
static const char *g_script_path = "/tmp/test_mcp_negotiation_server.sh";
static const char *g_child_pid_path = "/tmp/test_mcp_negotiation_child.pid";
static const char *g_pid_path = "/tmp/test_mcp_negotiation_server.pid";
static int g_port;

void setUp(void) { g_port = 0; }
void tearDown(void) {
    unlink(g_config_path);
    unlink(g_script_path);
    unlink(g_pid_path);
    unlink(g_child_pid_path);
}

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(content, f);
    fclose(f);
}

static void load_http_config(MCPClient *client, const char *type) {
    char json[512];
    snprintf(json, sizeof(json),
             "{\"mcpServers\":{\"srv\":{\"type\":\"%s\",\"url\":\"http://127.0.0.1:%d/%s\"}}}",
             type, g_port, strcmp(type, "sse") == 0 ? "sse" : "mcp");
    write_file(g_config_path, json);
    TEST_ASSERT_EQUAL(0, mcp_client_init(client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(client, g_config_path));
}

static int connect_state(MCPClient *client, MCPServerState *state) {
    memset(state, 0, sizeof(*state));
    ToolFunctionArray_init(&state->tools);
    state->config = &client->config.servers.data[0];
    return mcp_connect_server(state);
}

static void assert_lists_echo(MCPServerState *state) {
    char *response = NULL;
    TEST_ASSERT_EQUAL(0, mcp_send_request(state, "tools/list", NULL, &response));
    TEST_ASSERT_NOT_NULL(response);
    ToolFunction *tools = NULL;
    int count = 0;
    TEST_ASSERT_EQUAL(0, mcp_parse_tools(response, &tools, &count));
    TEST_ASSERT_EQUAL(1, count);
    TEST_ASSERT_EQUAL_STRING("echo", tools[0].name);
    free(tools[0].name);
    free(tools[0].description);
    for (int i = 0; i < tools[0].parameter_count; i++) {
        free(tools[0].parameters[i].name);
        free(tools[0].parameters[i].type);
        free(tools[0].parameters[i].description);
    }
    free(tools[0].parameters);
    free(tools);
    free(response);
}

void test_modern_http_sends_meta_and_headers_and_reads_sse(void) {
    g_port = mock_mcp_http_start(MOCK_MCP_MODERN);
    TEST_ASSERT_GREATER_THAN(0, g_port);
    MCPClient client;
    load_http_config(&client, "http");
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));
    TEST_ASSERT_EQUAL(MCP_ERA_MODERN, state.era);
    TEST_ASSERT_EQUAL_STRING("2026-07-28", state.protocol_version);

    assert_lists_echo(&state);
    const char *body = mock_mcp_http_last_body("tools/list");
    TEST_ASSERT_NOT_NULL(strstr(body, "io.modelcontextprotocol/protocolVersion"));
    TEST_ASSERT_NOT_NULL(strstr(body, "io.modelcontextprotocol/clientInfo"));
    TEST_ASSERT_NOT_NULL(strstr(body, "io.modelcontextprotocol/clientCapabilities"));
    const char *headers = mock_mcp_http_last_headers("tools/list");
    TEST_ASSERT_NOT_NULL(strstr(headers, "MCP-Protocol-Version: 2026-07-28"));
    TEST_ASSERT_NOT_NULL(strstr(headers, "Mcp-Method: tools/list"));
    TEST_ASSERT_NOT_NULL(strstr(headers, "text/event-stream"));

    char *response = NULL;
    TEST_ASSERT_EQUAL(0, mcp_send_request(&state, "tools/call", "{\"name\":\"echo\",\"arguments\":{}}", &response));
    free(response);
    TEST_ASSERT_NOT_NULL(strstr(mock_mcp_http_last_headers("tools/call"), "Mcp-Name: echo"));

    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

void test_legacy_streamable_http_initializes_and_echoes_session(void) {
    g_port = mock_mcp_http_start(MOCK_MCP_LEGACY_STREAMABLE);
    MCPClient client;
    load_http_config(&client, "http");
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));
    TEST_ASSERT_EQUAL(MCP_ERA_LEGACY, state.era);
    TEST_ASSERT_EQUAL_STRING("2025-03-26", state.protocol_version);

    assert_lists_echo(&state);
    TEST_ASSERT_NULL(strstr(mock_mcp_http_last_body("tools/list"), "_meta"));
    const char *headers = mock_mcp_http_last_headers("tools/list");
    TEST_ASSERT_NOT_NULL(strstr(headers, "Mcp-Session-Id: sess-42"));
    TEST_ASSERT_NOT_NULL(strstr(headers, "MCP-Protocol-Version: 2025-03-26"));

    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

static void check_legacy_sse(const char *type) {
    g_port = mock_mcp_http_start(MOCK_MCP_LEGACY_SSE);
    MCPClient client;
    load_http_config(&client, type);
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));
    TEST_ASSERT_EQUAL(MCP_ERA_LEGACY, state.era);
    assert_lists_echo(&state);
    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

void test_type_sse_uses_http_sse_transport(void) { check_legacy_sse("sse"); }

void test_http_server_falls_back_to_http_sse_endpoint(void) { check_legacy_sse("http"); }

void test_http_401_fails_connect_with_authorization_message(void) {
    g_port = mock_mcp_http_start(MOCK_MCP_AUTH);
    MCPClient client;
    load_http_config(&client, "http");
    MCPServerState state;
    TEST_ASSERT_EQUAL(-1, connect_state(&client, &state));
    TEST_ASSERT_NOT_NULL(strstr(state.connect_error, "needs authorization"));
    TEST_ASSERT_NOT_NULL(strstr(state.connect_error, "401"));
    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

void test_tool_call_401_returns_authorization_error_result(void) {
    g_port = mock_mcp_http_start(MOCK_MCP_MODERN);
    MCPClient client;
    load_http_config(&client, "http");
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&client));
    TEST_ASSERT_EQUAL(1, client.servers.count);

    mock_mcp_http_set_mode(MOCK_MCP_AUTH);
    ToolCall call = { .id = "c1", .name = "mcp_srv_echo", .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL(0, mcp_client_execute_tool(&client, &call, &result));
    TEST_ASSERT_EQUAL(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "needs authorization"));
    free(result.result);
    free(result.tool_call_id);

    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

static void write_stdio_server(void) {
    write_file(g_script_path,
        "#!/bin/sh\n"
        "[ -n \"$SPAWNS\" ] && echo x >> \"$SPAWNS\"\n"
        "[ -n \"$PIDFILE\" ] && echo $$ > \"$PIDFILE\"\n"
        "[ -n \"$CHILDPIDFILE\" ] && { sleep 60 >/dev/null 2>&1 & echo $! > \"$CHILDPIDFILE\"; }\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9][0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"server/discover\"'*)\n"
        "      [ \"$MODE\" = exit ] && exit 0\n"
        "      [ \"$MODE\" = eofsleep ] && { exec 1>&-; exec sleep 30; }\n"
        "      if [ \"$MODE\" = modern ]; then\n"
        "        echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"result\\\":{\\\"supportedVersions\\\":[\\\"2026-07-28\\\"]}}\"\n"
        "      else\n"
        "        echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"error\\\":{\\\"code\\\":-32601,\\\"message\\\":\\\"nope\\\"}}\"\n"
        "      fi;;\n"
        "    *'\"initialize\"'*)\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"result\\\":{\\\"protocolVersion\\\":\\\"2025-06-18\\\"}}\";;\n"
        "    *'\"tools/list\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\",\"params\":{}}'\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":99,\\\"result\\\":{}}\"\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"result\\\":{\\\"tools\\\":[{\\\"name\\\":\\\"echo\\\",\\\"description\\\":\\\"d\\\","
        "\\\"inputSchema\\\":{\\\"type\\\":\\\"object\\\",\\\"properties\\\":{\\\"text\\\":{\\\"type\\\":\\\"string\\\"}},\\\"required\\\":[\\\"text\\\"]}}]}}\";;\n"
        "  esac\n"
        "done\n");
    chmod(g_script_path, 0755);
}

static const char *g_spawns_path = "/tmp/test_mcp_negotiation_spawns";

static int count_spawns(void) {
    FILE *f = fopen(g_spawns_path, "r");
    int n = 0;
    while (f && fgets((char[8]){0}, 8, f)) {
        n++;
    }
    if (f) {
        fclose(f);
    }
    return n;
}

static void check_stdio(const char *mode, MCPProtocolEra era, int spawns) {
    write_stdio_server();
    unlink(g_spawns_path);
    char json[640];
    snprintf(json, sizeof(json),
             "{\"mcpServers\":{\"srv\":{\"type\":\"stdio\",\"command\":\"%s\","
             "\"env\":{\"MODE\":\"%s\",\"SPAWNS\":\"%s\"}}}}",
             g_script_path, mode, g_spawns_path);
    write_file(g_config_path, json);
    MCPClient client;
    TEST_ASSERT_EQUAL(0, mcp_client_init(&client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&client, g_config_path));
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));
    TEST_ASSERT_EQUAL(era, state.era);
    TEST_ASSERT_EQUAL(spawns, count_spawns());
    assert_lists_echo(&state);  /* skips the interleaved notification and the stray id 99 reply */
    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    unlink(g_spawns_path);
}

void test_stdio_modern_probe_succeeds(void) { check_stdio("modern", MCP_ERA_MODERN, 1); }

void test_stdio_falls_back_to_initialize(void) { check_stdio("legacy", MCP_ERA_LEGACY, 1); }

void test_stdio_server_exiting_on_probe_is_restarted_for_initialize(void) {
    check_stdio("exit", MCP_ERA_LEGACY, 2);
}

void test_stdio_server_closing_stdout_but_lingering_is_restarted(void) {
    check_stdio("eofsleep", MCP_ERA_LEGACY, 2);
}

static void ignore_signal(int sig) { (void)sig; }

static pid_t read_pid(const char *path) {
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    int pid = 0;
    TEST_ASSERT_EQUAL(1, fscanf(f, "%d", &pid));
    fclose(f);
    return (pid_t)pid;
}

/* A terminal Ctrl-C signals the foreground process group; the server must not be in it. */
void test_stdio_server_runs_in_its_own_session_and_survives_group_sigint(void) {
    write_stdio_server();
    char json[640];
    snprintf(json, sizeof(json),
             "{\"mcpServers\":{\"srv\":{\"type\":\"stdio\",\"command\":\"%s\","
             "\"env\":{\"MODE\":\"legacy\",\"PIDFILE\":\"%s\"}}}}",
             g_script_path, g_pid_path);
    write_file(g_config_path, json);
    MCPClient client;
    TEST_ASSERT_EQUAL(0, mcp_client_init(&client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&client, g_config_path));
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));

    pid_t server = read_pid(g_pid_path);
    TEST_ASSERT_NOT_EQUAL(getsid(0), getsid(server));

    /* A handler (not SIG_IGN) so the disposition resets to default across exec. */
    struct sigaction sa = {.sa_handler = ignore_signal};
    struct sigaction old;
    sigemptyset(&sa.sa_mask);
    TEST_ASSERT_EQUAL(0, sigaction(SIGINT, &sa, &old));
    TEST_ASSERT_EQUAL(0, killpg(getpgrp(), SIGINT));
    sigaction(SIGINT, &old, NULL);

    assert_lists_echo(&state);
    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    TEST_ASSERT_EQUAL(-1, kill(server, 0));
}

/* True once the process is gone or only a zombie awaiting a reaper. */
static int process_dead(pid_t pid) {
    char path[64], line[256];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) {
        return 1;
    }
    char *got = fgets(line, sizeof(line), f);
    fclose(f);
    char *state = got ? strrchr(line, ')') : NULL;
    return state && state[2] == 'Z';
}

void test_stdio_disconnect_kills_the_servers_own_children(void) {
    write_stdio_server();
    char json[640];
    snprintf(json, sizeof(json),
             "{\"mcpServers\":{\"srv\":{\"type\":\"stdio\",\"command\":\"%s\","
             "\"env\":{\"MODE\":\"legacy\",\"CHILDPIDFILE\":\"%s\"}}}}",
             g_script_path, g_child_pid_path);
    write_file(g_config_path, json);
    MCPClient client;
    TEST_ASSERT_EQUAL(0, mcp_client_init(&client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&client, g_config_path));
    MCPServerState state;
    TEST_ASSERT_EQUAL(0, connect_state(&client, &state));
    pid_t child = read_pid(g_child_pid_path);
    TEST_ASSERT_FALSE(process_dead(child));
    mcp_cleanup_server_state(&state);
    mcp_client_cleanup(&client);
    TEST_ASSERT_TRUE(process_dead(child));
}

int main(void) {
    /* Own process group, so the SIGINT above reaches only this test and its children. */
    setpgid(0, 0);
    UNITY_BEGIN();
    RUN_TEST(test_modern_http_sends_meta_and_headers_and_reads_sse);
    RUN_TEST(test_legacy_streamable_http_initializes_and_echoes_session);
    RUN_TEST(test_type_sse_uses_http_sse_transport);
    RUN_TEST(test_http_server_falls_back_to_http_sse_endpoint);
    RUN_TEST(test_http_401_fails_connect_with_authorization_message);
    RUN_TEST(test_tool_call_401_returns_authorization_error_result);
    RUN_TEST(test_stdio_modern_probe_succeeds);
    RUN_TEST(test_stdio_falls_back_to_initialize);
    RUN_TEST(test_stdio_server_exiting_on_probe_is_restarted_for_initialize);
    RUN_TEST(test_stdio_server_closing_stdout_but_lingering_is_restarted);
    RUN_TEST(test_stdio_server_runs_in_its_own_session_and_survives_group_sigint);
    RUN_TEST(test_stdio_disconnect_kills_the_servers_own_children);
    return UNITY_END();
}
