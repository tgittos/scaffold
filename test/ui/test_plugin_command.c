#include "unity/unity.h"
#include "ui/slash_commands.h"
#include "agent/session.h"
#include "agent/async_executor.h"
#include "plugin/plugin_manager.h"
#include "util/app_home.h"
#include "util/interrupt.h"
#include <ftw.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char tmpdir[256];
static AgentSession g_session;

/* %s slots: the manifest's commands array, then the command/execute branch body.
 * reply wraps its argument as the result of the current request. */
static const char *SCRIPT_TEMPLATE =
    "#!/bin/bash\n"
    "trap 'exit 0' TERM\n"
    "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      reply '{\"name\":\"cmds\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[],\"commands\":%s}'\n"
    "      ;;\n"
    "    *'\"method\":\"command/execute\"'*)\n"
    "      %s\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      reply '{\"status\":\"ok\"}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

static void start_plugin(const char *commands_json, const char *execute_body) {
    strcpy(tmpdir, "/tmp/scaffold_plugin_cmd_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char path[512];
    snprintf(path, sizeof(path), "%s/plugins", tmpdir);
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0755));
    snprintf(path, sizeof(path), "%s/plugins/cmds", tmpdir);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, SCRIPT_TEMPLATE, commands_json, execute_body);
    fclose(f);
    chmod(path, 0755);

    memset(&g_session, 0, sizeof(g_session));
    PluginManager *mgr = &g_session.plugin_manager;
    plugin_manager_init(mgr);
    TEST_ASSERT_EQUAL_INT(1, plugin_manager_discover(mgr));
    TEST_ASSERT_EQUAL_INT(0, plugin_manager_start_all(mgr, NULL));
    TEST_ASSERT_EQUAL_INT(1, mgr->plugins[0].initialized);
    slash_commands_init(&g_session);
}

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

void setUp(void) {
    tmpdir[0] = '\0';
    signal(SIGPIPE, SIG_IGN);
}

void tearDown(void) {
    PluginManager *mgr = &g_session.plugin_manager;
    for (int i = 0; i < mgr->count; i++) {
        if (mgr->plugins[i].pid > 0) {
            kill(mgr->plugins[i].pid, SIGKILL);
            waitpid(mgr->plugins[i].pid, NULL, 0);
        }
    }
    plugin_manager_shutdown_all(mgr);
    slash_commands_cleanup();
    interrupt_clear();
    if (tmpdir[0]) nftw(tmpdir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    app_home_cleanup();
}

static char g_out_path[64];
static char g_err_path[64];
static int g_saved_out = -1;
static int g_saved_err = -1;

static void begin_capture(void) {
    strcpy(g_out_path, "/tmp/test_plugin_cmd_out.XXXXXX");
    strcpy(g_err_path, "/tmp/test_plugin_cmd_err.XXXXXX");
    int out_fd = mkstemp(g_out_path);
    int err_fd = mkstemp(g_err_path);
    TEST_ASSERT_TRUE(out_fd >= 0 && err_fd >= 0);
    fflush(stdout);
    fflush(stderr);
    g_saved_out = dup(STDOUT_FILENO);
    g_saved_err = dup(STDERR_FILENO);
    dup2(out_fd, STDOUT_FILENO);
    dup2(err_fd, STDERR_FILENO);
    close(out_fd);
    close(err_fd);
}

static void read_file(const char *path, char *buf, size_t size) {
    FILE *in = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(buf, 1, size - 1, in);
    buf[n] = '\0';
    fclose(in);
    remove(path);
}

static void end_capture(char *out, size_t out_size, char *err, size_t err_size) {
    fflush(stdout);
    fflush(stderr);
    dup2(g_saved_out, STDOUT_FILENO);
    dup2(g_saved_err, STDERR_FILENO);
    close(g_saved_out);
    close(g_saved_err);
    read_file(g_out_path, out, out_size);
    read_file(g_err_path, err, err_size);
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void test_plugin_command_dispatch_prints_output(void) {
    start_plugin("[{\"name\":\"deploy\",\"description\":\"Deploy it\",\"timeout_ms\":5000}]",
                 "reply '{\"output\":\"deployed!\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_dispatch("/deploy foo bar", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NOT_NULL(strstr(out, "deployed!"));
}

void test_plugin_command_notice_beside_output(void) {
    start_plugin("[{\"name\":\"deploy\"}]",
                 "reply '{\"output\":\"deployed!\",\"notice\":\"bad config\\nignored\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_STRING("deployed!\n", out);
    TEST_ASSERT_EQUAL_STRING("cmds: bad config\n", err);
}

void test_plugin_command_notice_beside_error(void) {
    start_plugin("[{\"name\":\"deploy\"}]",
                 "reply '{\"error\":\"boom\",\"notice\":\"bad config\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "cmds: bad config\n"), err);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(err, "Error: /deploy: plugin 'cmds': boom"), err);
}

void test_plugin_command_error_path(void) {
    start_plugin("[{\"name\":\"deploy\"}]", "reply '{\"error\":\"boom\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_NOT_NULL(strstr(err, "Error: /deploy: plugin 'cmds': boom"));
}

void test_plugin_command_timeout_cap(void) {
    start_plugin("[{\"name\":\"deploy\",\"timeout_ms\":50}]", "sleep 30 & wait");
    char out[1024], err[1024];
    double start = now_seconds();
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(-1, rc);
    TEST_ASSERT_TRUE(now_seconds() - start < 10.0);
    TEST_ASSERT_NOT_NULL(strstr(err, "communication failed"));
}

void test_plugin_command_late_response_discarded(void) {
    start_plugin("[{\"name\":\"slow\",\"turn\":true,\"timeout_ms\":50},{\"name\":\"fast\"}]",
                 "case \"$line\" in *'\"name\":\"slow\"'*) sleep 0.3; reply '{\"output\":\"late\"}';; "
                 "*) reply '{\"output\":\"fast!\"}';; esac");
    char out[1024], err[1024];
    begin_capture();
    int slow_rc = slash_command_dispatch("/slow", &g_session);
    usleep(400000);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(-1, slow_rc);

    begin_capture();
    int fast_rc = slash_command_dispatch("/fast", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, fast_rc);
    TEST_ASSERT_NOT_NULL(strstr(out, "fast!"));
    TEST_ASSERT_NULL(strstr(out, "late"));
}

void test_plugin_command_ctrl_c_aborts(void) {
    start_plugin("[{\"name\":\"deploy\",\"turn\":true,\"timeout_ms\":30000}]", "sleep 30 & wait");
    char out[1024], err[1024];
    interrupt_handler_trigger();
    double start = now_seconds();
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    interrupt_clear();
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_NULL(strstr(err, "communication failed"));
    TEST_ASSERT_TRUE(now_seconds() - start < 1.0);
}

static void *trigger_interrupt_later(void *arg) {
    (void)arg;
    usleep(200000);
    interrupt_handler_trigger();
    return NULL;
}

void test_plugin_command_ctrl_c_mid_wait(void) {
    start_plugin("[{\"name\":\"deploy\",\"turn\":true,\"timeout_ms\":30000}]", "sleep 30 & wait");
    char out[1024], err[1024];
    pthread_t thread;
    double start = now_seconds();
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL, trigger_interrupt_later, NULL));
    begin_capture();
    int rc = slash_command_dispatch("/deploy", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    pthread_join(thread, NULL);
    interrupt_clear();
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_NULL(strstr(err, "communication failed"));
    TEST_ASSERT_TRUE(now_seconds() - start < 2.0);
}

void test_submit_stored_for_turn_command(void) {
    start_plugin("[{\"name\":\"listen\",\"turn\":true}]", "reply '{\"submit\":\"hi there\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_run_turn(&g_session, "/listen");
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);

    char *submit = slash_command_take_submit(ASYNC_EVENT_COMPLETE);
    TEST_ASSERT_EQUAL_STRING("hi there", submit);
    free(submit);
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_COMPLETE));
}

void test_submit_ignored_for_non_turn_command(void) {
    start_plugin("[{\"name\":\"listen\"}]", "reply '{\"submit\":\"hi there\"}'");
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_dispatch("/listen", &g_session);
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_COMPLETE));
    TEST_ASSERT_NOT_NULL(strstr(err, "Warning: /listen: plugin 'cmds': submit ignored (not a turn command)"));
}

static void run_listen_turn(void) {
    char out[1024], err[1024];
    begin_capture();
    int rc = slash_command_run_turn(&g_session, "/listen");
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);
}

void test_submit_discarded_unless_complete(void) {
    start_plugin("[{\"name\":\"listen\",\"turn\":true}]", "reply '{\"submit\":\"hi\"}'");

    run_listen_turn();
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_INTERRUPTED));
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_COMPLETE));

    run_listen_turn();
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_ERROR));
    TEST_ASSERT_NULL(slash_command_take_submit(ASYNC_EVENT_COMPLETE));
}

void test_submit_verbatim(void) {
    start_plugin("[{\"name\":\"listen\",\"turn\":true}]", "reply '{\"submit\":\"/help\"}'");
    char out[4096], err[1024];
    begin_capture();
    int rc = slash_command_run_turn(&g_session, "/listen");
    end_capture(out, sizeof(out), err, sizeof(err));
    TEST_ASSERT_EQUAL_INT(0, rc);

    char *submit = slash_command_take_submit(ASYNC_EVENT_COMPLETE);
    TEST_ASSERT_EQUAL_STRING("/help", submit);
    free(submit);
    TEST_ASSERT_NULL(strstr(out, "Available Commands"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_plugin_command_dispatch_prints_output);
    RUN_TEST(test_plugin_command_notice_beside_output);
    RUN_TEST(test_plugin_command_notice_beside_error);
    RUN_TEST(test_plugin_command_error_path);
    RUN_TEST(test_plugin_command_timeout_cap);
    RUN_TEST(test_plugin_command_late_response_discarded);
    RUN_TEST(test_plugin_command_ctrl_c_aborts);
    RUN_TEST(test_plugin_command_ctrl_c_mid_wait);
    RUN_TEST(test_submit_stored_for_turn_command);
    RUN_TEST(test_submit_ignored_for_non_turn_command);
    RUN_TEST(test_submit_discarded_unless_complete);
    RUN_TEST(test_submit_verbatim);
    return UNITY_END();
}
