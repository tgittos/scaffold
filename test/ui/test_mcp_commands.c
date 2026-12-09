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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_no_servers_configured);
    RUN_TEST(test_lists_status_reason_and_log_per_server);
    return UNITY_END();
}
