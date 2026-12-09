#include "../unity/unity.h"
#include "mcp/mcp_client.h"
#include "mock_mcp_http_server.h"
#include "tools/tools_system.h"
#include "util/app_home.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

static char g_home[64];
static char g_script[128];

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    snprintf(g_home, sizeof(g_home), "/tmp/test_mcp_startup_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_home));
    app_home_set_app_name("scaffold");
    TEST_ASSERT_EQUAL(0, app_home_init(g_home));
    snprintf(g_script, sizeof(g_script), "%s/server.sh", g_home);
}

void tearDown(void) {
    app_home_cleanup();
    char path[256];
    const char *files[] = { "server.sh", "config.json", "logs/mcp-my_srv_x.log", "logs/mcp-s.log", "logs/mcp-a.log", "logs/mcp-b.log", "logs/mcp-broken.log", "logs/mcp-mute.log" };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", g_home, files[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/logs", g_home);
    rmdir(path);
    rmdir(g_home);
}

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(content, f);
    fclose(f);
}

/* A legacy-era stdio server with one tool; it writes NOISE to stderr before answering. */
static void write_server_script(void) {
    write_file(g_script,
        "#!/bin/sh\n"
        "echo NOISE-FROM-SERVER >&2\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9][0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"server/discover\"'*)\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"error\\\":{\\\"code\\\":-32601,\\\"message\\\":\\\"nope\\\"}}\";;\n"
        "    *'\"initialize\"'*)\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"result\\\":{\\\"protocolVersion\\\":\\\"2025-06-18\\\"}}\";;\n"
        "    *'\"tools/list\"'*)\n"
        "      echo \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"id\\\":$id,\\\"result\\\":{\\\"tools\\\":[{\\\"name\\\":\\\"echo\\\",\\\"description\\\":\\\"d\\\","
        "\\\"inputSchema\\\":{\\\"type\\\":\\\"object\\\",\\\"properties\\\":{}}}]}}\";;\n"
        "  esac\n"
        "done\n");
    chmod(g_script, 0755);
}

static void load_config(MCPClient *client, const char *json) {
    char path[160];
    snprintf(path, sizeof(path), "%s/config.json", g_home);
    write_file(path, json);
    TEST_ASSERT_EQUAL(0, mcp_client_init(client));
    TEST_ASSERT_EQUAL(0, mcp_client_load_config(client, path));
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    char *buf = calloc(1, 4096);
    size_t n = fread(buf, 1, 4095, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

void test_server_stderr_goes_to_log_not_terminal_fds(void) {
    write_server_script();
    char config[256];
    snprintf(config, sizeof(config), "{\"mcpServers\":{\"my srv/x\":{\"command\":\"%s\"}}}", g_script);
    MCPClient client;
    load_config(&client, config);

    char out_path[160], err_path[160];
    snprintf(out_path, sizeof(out_path), "%s/out.txt", g_home);
    snprintf(err_path, sizeof(err_path), "%s/err.txt", g_home);
    fflush(NULL);
    int saved_out = dup(1), saved_err = dup(2);
    int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    dup2(out_fd, 1);
    dup2(err_fd, 2);
    int rc = mcp_client_connect_servers(&client);
    mcp_client_cleanup(&client);
    dup2(saved_out, 1);
    dup2(saved_err, 2);
    close(out_fd); close(err_fd); close(saved_out); close(saved_err);

    TEST_ASSERT_EQUAL(0, rc);
    char *out = read_all(out_path), *err = read_all(err_path);
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(out); free(err);

    char log_path[256];
    snprintf(log_path, sizeof(log_path), "%s/logs/mcp-my_srv_x.log", g_home);
    char *log = read_all(log_path);
    TEST_ASSERT_NOT_NULL(strstr(log, "NOISE-FROM-SERVER"));
    TEST_ASSERT_EQUAL_INT(0, strncmp(log, "--- 20", 6));
    TEST_ASSERT_NOT_NULL(strstr(log, "starting"));
    free(log);
}

void test_log_is_appended_with_a_header_per_start(void) {
    write_server_script();
    char config[256];
    snprintf(config, sizeof(config), "{\"mcpServers\":{\"s\":{\"command\":\"%s\"}}}", g_script);
    for (int i = 0; i < 2; i++) {
        MCPClient client;
        load_config(&client, config);
        TEST_ASSERT_EQUAL(0, mcp_client_connect_servers(&client));
        mcp_client_cleanup(&client);
    }
    char log_path[256];
    snprintf(log_path, sizeof(log_path), "%s/logs/mcp-s.log", g_home);
    char *log = read_all(log_path);
    const char *first = strstr(log, "--- ");
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(strstr(first + 4, "--- "));
    free(log);
}

void test_summary_omits_zero_counts(void) {
    char line[256];
    MCPStatusCounts none = {0};
    TEST_ASSERT_EQUAL(0, mcp_format_summary(&none, 1, line, sizeof(line)));
    TEST_ASSERT_EQUAL_STRING("", line);

    MCPStatusCounts mixed = { .connected = 3, .needs_auth = 4, .failed = 1 };
    TEST_ASSERT_EQUAL(1, mcp_format_summary(&mixed, 1, line, sizeof(line)));
    TEST_ASSERT_EQUAL_STRING("MCP: 3 connected, 4 need sign-in, 1 failed \xe2\x80\x94 /mcp for details", line);

    MCPStatusCounts only_skipped = { .skipped = 2 };
    TEST_ASSERT_EQUAL(1, mcp_format_summary(&only_skipped, 0, line, sizeof(line)));
    TEST_ASSERT_EQUAL_STRING("MCP: 2 skipped", line);
}

static pthread_mutex_t g_done_lock;
static int g_settled_calls;

static void on_settled(MCPClient *client, void *ctx) {
    (void)client; (void)ctx;
    pthread_mutex_lock(&g_done_lock);
    g_settled_calls++;
    pthread_mutex_unlock(&g_done_lock);
}

static int settled_calls(void) {
    pthread_mutex_lock(&g_done_lock);
    int n = g_settled_calls;
    pthread_mutex_unlock(&g_done_lock);
    return n;
}

static void *poll_status(void *arg) {
    MCPClient *client = arg;
    for (int i = 0; i < 2000 && settled_calls() == 0; i++) {
        size_t n = 0;
        free(mcp_client_snapshot(client, &n));
        MCPStatusCounts c = mcp_client_counts(client);
        (void)c;
        usleep(1000);
    }
    return NULL;
}

static int has_tool(const ToolRegistry *reg, const char *name) {
    for (size_t i = 0; i < reg->functions.count; i++) {
        if (strcmp(reg->functions.data[i].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

void test_background_connect_settles_each_status_and_registers_tools_later(void) {
    write_server_script();
    int port = mock_mcp_http_start(MOCK_MCP_AUTH);
    TEST_ASSERT_GREATER_THAN(0, port);
    char config[768];
    snprintf(config, sizeof(config),
        "{\"mcpServers\":{"
        "\"a\":{\"command\":\"%s\"},"
        "\"b\":{\"command\":\"%s\"},"
        "\"broken\":{\"command\":\"/nonexistent/mcp-server\"},"
        "\"authme\":{\"url\":\"http://127.0.0.1:%d/mcp\"}}}",
        g_script, g_script, port);
    MCPClient client;
    load_config(&client, config);
    MCPServerConfig skipped = {0};
    skipped.name = strdup("untrusted");
    skipped.skip_reason = strdup("project not trusted");
    StringArray_init(&skipped.args, free);
    KeyValueArray_init(&skipped.env_vars);
    KeyValueArray_init(&skipped.headers);
    TEST_ASSERT_EQUAL(0, mcp_client_upsert_server_config(&client, skipped));
    pthread_mutex_init(&g_done_lock, NULL);
    g_settled_calls = 0;

    ToolRegistry registry;
    init_tool_registry(&registry);

    TEST_ASSERT_EQUAL(0, mcp_client_start_connect(&client, on_settled, NULL));
    pthread_t poller;
    pthread_create(&poller, NULL, poll_status, &client);
    for (int i = 0; i < 1000 && settled_calls() == 0; i++) {
        usleep(10000);
    }
    pthread_join(poller, NULL);
    TEST_ASSERT_EQUAL(1, settled_calls());

    /* Registered after startup, on the caller's thread; a second call adds nothing. */
    TEST_ASSERT_FALSE(has_tool(&registry, "mcp_a_echo"));
    TEST_ASSERT_EQUAL(0, mcp_client_register_tools(&client, &registry));
    size_t after_first = registry.functions.count;
    TEST_ASSERT_TRUE(has_tool(&registry, "mcp_a_echo"));
    TEST_ASSERT_TRUE(has_tool(&registry, "mcp_b_echo"));
    TEST_ASSERT_EQUAL(0, mcp_client_register_tools(&client, &registry));
    TEST_ASSERT_EQUAL(after_first, registry.functions.count);

    MCPStatusCounts c = mcp_client_counts(&client);
    TEST_ASSERT_EQUAL(2, c.connected);
    TEST_ASSERT_EQUAL(1, c.failed);
    TEST_ASSERT_EQUAL(1, c.needs_auth);
    TEST_ASSERT_EQUAL(1, c.skipped);
    TEST_ASSERT_EQUAL(0, c.connecting);

    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&client, &n);
    TEST_ASSERT_EQUAL(5, n);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(infos[i].name, "a") == 0) {
            TEST_ASSERT_EQUAL(1, infos[i].tool_count);
            TEST_ASSERT_NOT_NULL(strstr(infos[i].log_path, "logs/mcp-a.log"));
        } else if (strcmp(infos[i].name, "untrusted") == 0) {
            TEST_ASSERT_EQUAL_STRING("project not trusted", infos[i].reason);
        } else if (strcmp(infos[i].name, "authme") == 0) {
            TEST_ASSERT_NOT_NULL(strstr(infos[i].reason, "needs authorization"));
            TEST_ASSERT_EQUAL_STRING("", infos[i].log_path);
        }
    }
    free(infos);

    cleanup_tool_registry(&registry);
    pthread_mutex_destroy(&g_done_lock);
    mcp_client_cleanup(&client);
    mock_mcp_http_stop();
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* A listening socket that never accepts: connects and writes succeed, no reply comes. */
static int listen_silent(int *port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    TEST_ASSERT_EQUAL(0, bind(fd, (struct sockaddr *)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL(0, listen(fd, 4));
    socklen_t len = sizeof(addr);
    TEST_ASSERT_EQUAL(0, getsockname(fd, (struct sockaddr *)&addr, &len));
    *port = ntohs(addr.sin_port);
    return fd;
}

void test_cleanup_aborts_connects_that_never_get_an_answer(void) {
    int before = dup(0);
    close(before);
    write_file(g_script, "#!/bin/sh\ncat > /dev/null\n");
    chmod(g_script, 0755);
    int port = 0;
    int silent = listen_silent(&port);
    char config[512];
    snprintf(config, sizeof(config),
        "{\"mcpServers\":{\"mute\":{\"command\":\"%s\"},\"deaf\":{\"url\":\"http://127.0.0.1:%d/mcp\"}}}",
        g_script, port);
    MCPClient client;
    load_config(&client, config);

    TEST_ASSERT_EQUAL(0, mcp_client_start_connect(&client, NULL, NULL));
    usleep(300000);
    TEST_ASSERT_EQUAL(2, mcp_client_counts(&client).connecting);

    double start = now_ms();
    mcp_client_cleanup(&client);
    TEST_ASSERT_LESS_THAN(1000.0, now_ms() - start);

    close(silent);
    int after = dup(0);
    close(after);
    TEST_ASSERT_EQUAL(before, after);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_server_stderr_goes_to_log_not_terminal_fds);
    RUN_TEST(test_log_is_appended_with_a_header_per_start);
    RUN_TEST(test_summary_omits_zero_counts);
    RUN_TEST(test_background_connect_settles_each_status_and_registers_tools_later);
    RUN_TEST(test_cleanup_aborts_connects_that_never_get_an_answer);
    return UNITY_END();
}
