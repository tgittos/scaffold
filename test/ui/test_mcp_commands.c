#include "../unity/unity.h"
#include "ui/mcp_commands.h"
#include "agent/session.h"
#include "ui/tui/app/ui.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

static AgentSession g_session;
static const char *g_out = "/tmp/test_mcp_commands_out.txt";

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    memset(&g_session, 0, sizeof(g_session));
}
void tearDown(void) {
    mcp_client_cleanup(&g_session.mcp_client);
    unlink(g_out);
}

static char *run_command(void) {
    ui_print_flush(UI_OUT);
    fflush(NULL);
    int saved = dup(1);
    int fd = open(g_out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 1);
    close(fd);
    int rc = process_mcp_command("", &g_session);
    ui_print_flush(UI_OUT);
    fflush(NULL);
    dup2(saved, 1);
    close(saved);
    TEST_ASSERT_EQUAL(0, rc);

    FILE *f = fopen(g_out, "r");
    TEST_ASSERT_NOT_NULL(f);
    char *buf = calloc(1, 4096);
    size_t n = fread(buf, 1, 4095, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

void test_no_servers_configured(void) {
    TEST_ASSERT_EQUAL(0, mcp_client_init(&g_session.mcp_client));
    char *out = run_command();
    TEST_ASSERT_NOT_NULL(strstr(out, "No MCP servers configured"));
    free(out);
}

void test_lists_status_reason_and_log_per_server(void) {
    const char *path = "/tmp/test_mcp_commands_cfg.json";
    FILE *f = fopen(path, "w");
    fputs("{\"mcpServers\":{\"broken\":{\"command\":\"/nonexistent/mcp-server\"}}}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, mcp_client_init(&g_session.mcp_client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(&g_session.mcp_client, path));
    unlink(path);
    TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&g_session.mcp_client));

    char *out = run_command();
    TEST_ASSERT_NOT_NULL(strstr(out, "broken"));
    TEST_ASSERT_NOT_NULL(strstr(out, "failed"));
    TEST_ASSERT_NOT_NULL(strstr(out, "Source: /tmp/test_mcp_commands_cfg.json"));
    TEST_ASSERT_NOT_NULL(strstr(out, "Reason: "));
    free(out);
}

static MCPServerInfo info_with(MCPServerStatus status) {
    MCPServerInfo i = {0};
    snprintf(i.name, sizeof(i.name), "docs");
    i.status = status;
    return i;
}

static void assert_actions(MCPServerStatus status, int signed_in, const char *want) {
    MCPServerInfo i = info_with(status);
    const char *values[4];
    int n = mcp_panel_actions(&i, signed_in, values);
    char got[64] = "";
    for (int k = 0; k < n; k++) {
        strcat(got, k ? "," : "");
        strcat(got, values[k]);
    }
    TEST_ASSERT_EQUAL_STRING(want, got);
}

void test_panel_offers_actions_by_status(void) {
    assert_actions(MCP_STATUS_NEEDS_AUTH, 0, "signin,reconnect,back");
    assert_actions(MCP_STATUS_NEEDS_AUTH, 1, "signin,signout,reconnect,back");
    assert_actions(MCP_STATUS_CONNECTED, 1, "signout,reconnect,back");
    assert_actions(MCP_STATUS_CONNECTED, 0, "reconnect,back");
    assert_actions(MCP_STATUS_FAILED, 0, "reconnect,back");
    assert_actions(MCP_STATUS_SKIPPED, 0, "back");
    assert_actions(MCP_STATUS_CONNECTING, 0, "back");
}

void test_panel_row_shows_status_reason_and_source(void) {
    MCPServerInfo i = info_with(MCP_STATUS_NEEDS_AUTH);
    snprintf(i.reason, sizeof(i.reason), "needs sign-in");
    snprintf(i.source, sizeof(i.source), "/p/.mcp.json");
    char label[128], hint[256];
    mcp_panel_row(&i, label, sizeof(label), hint, sizeof(hint));
    TEST_ASSERT_EQUAL_STRING("docs  needs sign-in", label);
    TEST_ASSERT_EQUAL_STRING("needs sign-in \xc2\xb7 /p/.mcp.json", hint);

    i = info_with(MCP_STATUS_CONNECTED);
    i.tool_count = 3;
    mcp_panel_row(&i, label, sizeof(label), hint, sizeof(hint));
    TEST_ASSERT_EQUAL_STRING("docs  connected (3 tools)", label);
    TEST_ASSERT_EQUAL_STRING("", hint);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_no_servers_configured);
    RUN_TEST(test_lists_status_reason_and_log_per_server);
    RUN_TEST(test_panel_offers_actions_by_status);
    RUN_TEST(test_panel_row_shows_status_reason_and_source);
    return UNITY_END();
}
