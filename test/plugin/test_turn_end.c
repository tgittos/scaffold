#include "unity/unity.h"
#include "agent/async_executor.h"
#include "agent/session.h"
#include "plugin/plugin_manager.h"
#include "util/app_home.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

static char tmpdir[256];
static char log_path[300];

/* Plugin that records every request line it receives. */
static void write_plugin(void) {
    snprintf(tmpdir, sizeof(tmpdir), "/tmp/scaffold_turn_end_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char plugins[300], script[320];
    snprintf(plugins, sizeof(plugins), "%s/plugins", tmpdir);
    mkdir(plugins, 0755);
    snprintf(script, sizeof(script), "%s/recorder", plugins);
    snprintf(log_path, sizeof(log_path), "%s/log", tmpdir);

    FILE *f = fopen(script, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
        "#!/bin/sh\n"
        "while IFS= read -r line; do\n"
        "  echo \"$line\" >> '%s'\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"name\":\"recorder\",\"version\":\"1.0.0\",\"priority\":500,\"hooks\":[\"turn_end\"],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":{\"ok\":true}}'; exit 0 ;;\n"
        "    *)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"action\":\"continue\"}}' ;;\n"
        "  esac\n"
        "done\n", log_path);
    fclose(f);
    chmod(script, 0755);
}

static void cleanup(void) {
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmpdir);
    if (system(cmd) != 0) { /* best effort */ }
}

/* Number of logged requests containing needle. */
static int count_logged(const char *needle) {
    FILE *f = fopen(log_path, "r");
    if (!f) return 0;
    char line[2048];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) n++;
    }
    fclose(f);
    return n;
}

static int turn_result;
static int run_turn(AgentSession *s, void *arg) {
    (void)s; (void)arg;
    return turn_result;
}

static void start_session(AgentSession *session, const char *mode) {
    memset(session, 0, sizeof(*session));
    plugin_manager_init(&session->plugin_manager);
    plugin_manager_set_context(&session->plugin_manager, mode, "sess-42");
    plugin_manager_discover(&session->plugin_manager);
    plugin_manager_start_all(&session->plugin_manager, NULL);
    TEST_ASSERT_EQUAL(1, session->plugin_manager.plugins[0].initialized);
}

static void run_one_turn(AgentSession *session, int result) {
    async_executor_t *ex = async_executor_create(session);
    TEST_ASSERT_NOT_NULL(ex);
    turn_result = result;
    TEST_ASSERT_EQUAL(0, async_executor_run(ex, run_turn, NULL, NULL));

    int fd = async_executor_get_notify_fd(ex);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {5, 0};
    TEST_ASSERT_EQUAL(1, select(fd + 1, &set, NULL, NULL, &tv));
    TEST_ASSERT_NOT_EQUAL(0, async_executor_process_events(ex));
    async_executor_destroy(ex);
}

static void test_initialize_carries_mode_and_session_id(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    TEST_ASSERT_EQUAL(1, count_logged("\"mode\":\"repl\""));
    TEST_ASSERT_EQUAL(1, count_logged("\"session_id\":\"sess-42\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_initialize_omits_mode_when_unset(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, NULL);
    TEST_ASSERT_EQUAL(0, count_logged("\"mode\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_turn_end_fires_once_on_normal_finish(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    run_one_turn(&session, 0);
    TEST_ASSERT_EQUAL(1, count_logged("hook/turn_end"));
    TEST_ASSERT_EQUAL(1, count_logged("\"status\":\"completed\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_turn_end_fires_once_on_interrupt(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    run_one_turn(&session, -2);
    TEST_ASSERT_EQUAL(1, count_logged("hook/turn_end"));
    TEST_ASSERT_EQUAL(1, count_logged("\"status\":\"interrupted\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_turn_end_fires_once_on_error(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    run_one_turn(&session, -1);
    TEST_ASSERT_EQUAL(1, count_logged("hook/turn_end"));
    TEST_ASSERT_EQUAL(1, count_logged("\"status\":\"error\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_turn_end_fires_once_on_context_full(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    run_one_turn(&session, SESSION_CONTEXT_FULL);
    TEST_ASSERT_EQUAL(1, count_logged("hook/turn_end"));
    TEST_ASSERT_EQUAL(1, count_logged("\"status\":\"error\""));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

static void test_turn_end_fires_per_turn(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    run_one_turn(&session, 0);
    run_one_turn(&session, 0);
    TEST_ASSERT_EQUAL(2, count_logged("hook/turn_end"));
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_initialize_carries_mode_and_session_id);
    RUN_TEST(test_initialize_omits_mode_when_unset);
    RUN_TEST(test_turn_end_fires_once_on_normal_finish);
    RUN_TEST(test_turn_end_fires_once_on_interrupt);
    RUN_TEST(test_turn_end_fires_once_on_error);
    RUN_TEST(test_turn_end_fires_once_on_context_full);
    RUN_TEST(test_turn_end_fires_per_turn);
    return UNITY_END();
}
