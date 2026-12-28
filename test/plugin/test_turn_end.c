#include "unity/unity.h"
#include "agent/async_executor.h"
#include "agent/session.h"
#include "plugin/plugin_manager.h"
#include "util/app_home.h"
#include "util/interrupt.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

static char tmpdir[256];
static char log_path[300];
static char hold_path[300];

/* Plugin that records every request line it receives. While <tmpdir>/hold
 * exists it holds its turn_end reply back. */
static void write_plugin(void) {
    snprintf(tmpdir, sizeof(tmpdir), "/tmp/scaffold_turn_end_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char plugins[300], script[320];
    snprintf(plugins, sizeof(plugins), "%s/plugins", tmpdir);
    mkdir(plugins, 0755);
    snprintf(script, sizeof(script), "%s/recorder", plugins);
    snprintf(log_path, sizeof(log_path), "%s/log", tmpdir);
    snprintf(hold_path, sizeof(hold_path), "%s/hold", tmpdir);

    FILE *f = fopen(script, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
        "#!/bin/bash\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  echo \"$line\" >> '%s'\n"
        "  case \"$line\" in *hook/turn_end*) while [ -e '%s' ]; do sleep 0.01; done ;; esac\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"recorder\",\"version\":\"1.0.0\",\"priority\":500,\"hooks\":[\"turn_end\"],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"ok\":true}}'; exit 0 ;;\n"
        "    *)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\"}}' ;;\n"
        "  esac\n"
        "done\n", log_path, hold_path);
    fclose(f);
    chmod(script, 0755);
}

static void cleanup(void) {
    char path[400];
    snprintf(path, sizeof(path), "%s/plugins/recorder", tmpdir);
    unlink(path);
    snprintf(path, sizeof(path), "%s/plugins", tmpdir);
    rmdir(path);
    unlink(log_path);
    unlink(hold_path);
    rmdir(tmpdir);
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

/* A turn ended by Ctrl+C mid-stream: the flag is still raised when the turn
 * function returns, as a streaming abort leaves it. */
static int run_interrupted_turn(AgentSession *s, void *arg) {
    (void)s; (void)arg;
    interrupt_handler_trigger();
    return -2;
}

static void hold_turn_end(void) {
    FILE *f = fopen(hold_path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
}

/* Waits for the plugin to log a request containing needle. */
static void wait_logged(const char *needle) {
    for (int i = 0; i < 500 && count_logged(needle) == 0; i++) usleep(10000);
    TEST_ASSERT_EQUAL(1, count_logged(needle));
}

static int wait_event(async_executor_t *ex, int timeout_s) {
    int fd = async_executor_get_notify_fd(ex);
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {timeout_s, 0};
    TEST_ASSERT_EQUAL(1, select(fd + 1, &set, NULL, NULL, &tv));
    return async_executor_process_events(ex);
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* The turn's own Ctrl+C is settled before turn_end goes out, so the executor
 * waits for the plugin's reply instead of abandoning it. */
static void test_turn_end_waits_for_reply_after_ctrl_c(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    hold_turn_end();
    async_executor_t *ex = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(ex);
    TEST_ASSERT_EQUAL(0, async_executor_run(ex, run_interrupted_turn, NULL, NULL));

    wait_logged("hook/turn_end");
    TEST_ASSERT_EQUAL(1, async_executor_is_running(ex));
    unlink(hold_path);
    TEST_ASSERT_EQUAL(ASYNC_EVENT_INTERRUPTED, wait_event(ex, 5));
    TEST_ASSERT_EQUAL(1, count_logged("\"status\":\"interrupted\""));
    TEST_ASSERT_EQUAL(0, interrupt_pending());
    async_executor_destroy(ex);
    plugin_manager_shutdown_all(&session.plugin_manager);
    cleanup();
}

/* A Ctrl+C pressed while turn_end hangs abandons the request: the turn is
 * over sooner than the 5 s plugin timeout counted from the request alone. */
static void test_ctrl_c_cuts_hung_turn_end_short(void) {
    write_plugin();
    AgentSession session;
    start_session(&session, "repl");
    hold_turn_end();
    async_executor_t *ex = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(ex);
    turn_result = 0;
    const double start = now_seconds();
    TEST_ASSERT_EQUAL(0, async_executor_run(ex, run_turn, NULL, NULL));

    wait_logged("hook/turn_end");
    async_executor_cancel(ex);
    TEST_ASSERT_NOT_EQUAL(0, wait_event(ex, 10));
    const double elapsed = now_seconds() - start;
    unlink(hold_path);
    TEST_ASSERT_TRUE(elapsed < PLUGIN_TIMEOUT_MS / 1000.0);
    TEST_ASSERT_EQUAL(0, interrupt_pending());
    async_executor_destroy(ex);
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
    RUN_TEST(test_turn_end_waits_for_reply_after_ctrl_c);
    RUN_TEST(test_ctrl_c_cuts_hung_turn_end_short);
    RUN_TEST(test_turn_end_fires_once_on_error);
    RUN_TEST(test_turn_end_fires_once_on_context_full);
    RUN_TEST(test_turn_end_fires_per_turn);
    return UNITY_END();
}
