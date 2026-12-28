#include "unity/unity.h"
#include "plugin/plugin_manager.h"
#include "plugin/plugin_protocol.h"
#include "util/app_home.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

/* Helper: join two path segments via malloc */
static char *join_path(const char *a, const char *b) {
    size_t len = strlen(a) + 1 + strlen(b) + 1;
    char *out = malloc(len);
    if (out) sprintf(out, "%s/%s", a, b);
    return out;
}

/* --- Init tests --- */

static void test_init_zeroes(void) {
    PluginManager mgr;
    mgr.count = 42;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(0, mgr.count);
    for (int i = 0; i < MAX_PLUGINS; i++) {
        TEST_ASSERT_NULL(mgr.plugins[i].path);
        TEST_ASSERT_EQUAL(0, mgr.plugins[i].pid);
        TEST_ASSERT_EQUAL(0, mgr.plugins[i].initialized);
    }
}

static void test_init_null(void) {
    plugin_manager_init(NULL);
}

/* --- Discover tests --- */

static void test_discover_missing_dir(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_discover(&mgr));
    TEST_ASSERT_EQUAL(0, mgr.count);

    rmdir(tmpdir);
}

static void test_discover_empty_dir(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char *plugins_path = join_path(tmpdir, "plugins");
    mkdir(plugins_path, 0755);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_discover(&mgr));

    rmdir(plugins_path);
    free(plugins_path);
    rmdir(tmpdir);
}

static void test_discover_finds_executables(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char *plugins_path = join_path(tmpdir, "plugins");
    mkdir(plugins_path, 0755);

    char *exe_path = join_path(plugins_path, "test-plugin");
    FILE *f = fopen(exe_path, "w");
    fprintf(f, "#!/bin/sh\n");
    fclose(f);
    chmod(exe_path, 0755);

    char *noexe_path = join_path(plugins_path, "readme.txt");
    f = fopen(noexe_path, "w");
    fprintf(f, "not a plugin\n");
    fclose(f);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(1, plugin_manager_discover(&mgr));
    TEST_ASSERT_EQUAL(1, mgr.count);
    TEST_ASSERT_NOT_NULL(mgr.plugins[0].path);
    TEST_ASSERT_NOT_NULL(strstr(mgr.plugins[0].path, "test-plugin"));

    pthread_mutex_destroy(&mgr.plugins[0].ipc_lock);
    free(mgr.plugins[0].path);
    unlink(exe_path);
    unlink(noexe_path);
    free(exe_path);
    free(noexe_path);
    rmdir(plugins_path);
    free(plugins_path);
    rmdir(tmpdir);
}

static void test_discover_skips_hidden(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char *plugins_path = join_path(tmpdir, "plugins");
    mkdir(plugins_path, 0755);

    char *hidden_path = join_path(plugins_path, ".hidden-plugin");
    FILE *f = fopen(hidden_path, "w");
    fprintf(f, "#!/bin/sh\n");
    fclose(f);
    chmod(hidden_path, 0755);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_discover(&mgr));

    unlink(hidden_path);
    free(hidden_path);
    rmdir(plugins_path);
    free(plugins_path);
    rmdir(tmpdir);
}

static void test_discover_skips_symlinks(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char *plugins_path = join_path(tmpdir, "plugins");
    mkdir(plugins_path, 0755);

    /* Create a real executable */
    char *real_path = join_path(tmpdir, "real-plugin");
    FILE *f = fopen(real_path, "w");
    fprintf(f, "#!/bin/sh\n");
    fclose(f);
    chmod(real_path, 0755);

    /* Create a symlink to it inside plugins dir */
    char *link_path = join_path(plugins_path, "link-plugin");
    symlink(real_path, link_path);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_discover(&mgr));
    TEST_ASSERT_EQUAL(0, mgr.count);

    unlink(link_path);
    unlink(real_path);
    free(link_path);
    free(real_path);
    rmdir(plugins_path);
    free(plugins_path);
    rmdir(tmpdir);
}

/* --- Shutdown with no plugins --- */

static void test_shutdown_empty(void) {
    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_shutdown_all(&mgr);
    TEST_ASSERT_EQUAL(0, mgr.count);
}

static void test_shutdown_null(void) {
    plugin_manager_shutdown_all(NULL);
}

/* --- Send stamped request with bad FDs / dead process --- */

static void test_send_request_bad_fds(void) {
    PluginProcess p;
    memset(&p, 0, sizeof(p));
    p.stdin_fd = -1;
    p.stdout_fd = -1;
    p.pid = 0;
    pthread_mutex_init(&p.ipc_lock, NULL);

    char *response = NULL;
    TEST_ASSERT_EQUAL(-1, plugin_send_stamped_request(&p, "{\"id\":0}", 0, 0, &response));
    TEST_ASSERT_NULL(response);

    pthread_mutex_destroy(&p.ipc_lock);
}

/* --- Execute tool with no manager --- */

static void test_execute_tool_no_manager(void) {
    ToolCall call = { .id = "1", .name = "plugin_foo_bar", .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL(-1, plugin_manager_execute_tool(NULL, &call, &result));
}

static void test_execute_tool_not_plugin_name(void) {
    PluginManager mgr;
    plugin_manager_init(&mgr);

    ToolCall call = { .id = "1", .name = "regular_tool", .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL(-1, plugin_manager_execute_tool(&mgr, &call, &result));
}

/* --- Name validation tests --- */

static void test_validate_name_valid(void) {
    TEST_ASSERT_EQUAL(0, plugin_validate_name("myplugin"));
    TEST_ASSERT_EQUAL(0, plugin_validate_name("a"));
    TEST_ASSERT_EQUAL(0, plugin_validate_name("my-plugin"));
    TEST_ASSERT_EQUAL(0, plugin_validate_name("Plugin123"));
    TEST_ASSERT_EQUAL(0, plugin_validate_name("x"));
}

static void test_validate_name_null(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name(NULL));
}

static void test_validate_name_empty(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name(""));
}

static void test_validate_name_with_underscore(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("my_plugin"));
}

static void test_validate_name_with_slash(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("my/plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("my\\plugin"));
}

static void test_validate_name_rejects_special_chars(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("bad plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("bad;plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("bad.plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("bad@plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("\"; rm -rf /"));
}

static void test_validate_name_must_start_with_letter(void) {
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("1plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("-plugin"));
    TEST_ASSERT_EQUAL(-1, plugin_validate_name("0"));
}

static void test_validate_name_too_long(void) {
    char long_name[66];
    memset(long_name, 'a', 65);
    long_name[65] = '\0';
    TEST_ASSERT_EQUAL(-1, plugin_validate_name(long_name));

    long_name[64] = '\0';
    TEST_ASSERT_EQUAL(0, plugin_validate_name(long_name));
}

/* --- Alive check tests --- */

static void test_check_alive_not_initialized(void) {
    PluginProcess p;
    memset(&p, 0, sizeof(p));
    p.pid = 0;
    p.initialized = 0;
    TEST_ASSERT_EQUAL(0, plugin_check_alive(&p));
}

static void test_check_alive_null(void) {
    TEST_ASSERT_EQUAL(0, plugin_check_alive(NULL));
}

static void test_check_alive_dead_pid(void) {
    PluginProcess p;
    memset(&p, 0, sizeof(p));
    p.pid = 999999;
    p.initialized = 1;
    p.stdin_fd = -1;
    p.stdout_fd = -1;
    TEST_ASSERT_EQUAL(0, plugin_check_alive(&p));
    TEST_ASSERT_EQUAL(0, p.initialized);
    TEST_ASSERT_EQUAL(0, p.pid);
}

/* --- Get plugins dir --- */

static void test_get_plugins_dir(void) {
    char tmpdir[] = "/tmp/scaffold_test_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    char *dir = plugin_manager_get_plugins_dir();
    TEST_ASSERT_NOT_NULL(dir);
    TEST_ASSERT_NOT_NULL(strstr(dir, "plugins"));
    free(dir);

    rmdir(tmpdir);
}

/* --- shutdown_one tests --- */

static void test_shutdown_one_null(void) {
    plugin_manager_shutdown_one(NULL, 0);
}

static void test_shutdown_one_out_of_bounds(void) {
    PluginManager mgr;
    plugin_manager_init(&mgr);
    mgr.count = 1;
    /* Should not crash with out-of-bounds index */
    plugin_manager_shutdown_one(&mgr, -1);
    plugin_manager_shutdown_one(&mgr, 1);
    plugin_manager_shutdown_one(&mgr, 100);
}

static void test_shutdown_one_uninitialized(void) {
    PluginManager mgr;
    plugin_manager_init(&mgr);
    mgr.count = 1;
    mgr.plugins[0].path = NULL;
    mgr.plugins[0].pid = 0;
    mgr.plugins[0].stdin_fd = -1;
    mgr.plugins[0].stdout_fd = -1;
    mgr.plugins[0].initialized = 0;
    /* Should not crash on uninitialized plugin */
    plugin_manager_shutdown_one(&mgr, 0);
}

/* --- Plugin-initiated messages --- */

#define INTERRUPT_LINE "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/interrupt\"}\n"

static void fake_plugin(PluginManager *mgr, int stdin_fd) {
    plugin_manager_init(mgr);
    PluginProcess *p = &mgr->plugins[0];
    p->stdin_fd = stdin_fd;
    p->stdout_fd = -1;
    p->initialized = 1;
    pthread_mutex_init(&p->ipc_lock, NULL);
    mgr->count = 1;
}

static void test_interrupt_written_to_plugin(void) {
    int fds[2];
    TEST_ASSERT_EQUAL(0, pipe(fds));
    PluginManager mgr;
    fake_plugin(&mgr, fds[1]);

    TEST_ASSERT_EQUAL(1, plugin_manager_send_interrupt(&mgr));
    char buf[256] = {0};
    TEST_ASSERT_EQUAL((ssize_t)strlen(INTERRUPT_LINE), read(fds[0], buf, sizeof(buf) - 1));
    TEST_ASSERT_EQUAL_STRING(INTERRUPT_LINE, buf);

    pthread_mutex_destroy(&mgr.plugins[0].ipc_lock);
    close(fds[0]);
    close(fds[1]);
}

/* A plugin that stopped reading never holds up the caller. */
static void test_interrupt_dropped_when_pipe_full(void) {
    int fds[2];
    TEST_ASSERT_EQUAL(0, pipe(fds));
    fcntl(fds[1], F_SETFL, O_NONBLOCK);
    while (write(fds[1], "x", 1) == 1) {}
    fcntl(fds[1], F_SETFL, 0);
    PluginManager mgr;
    fake_plugin(&mgr, fds[1]);

    TEST_ASSERT_EQUAL(0, plugin_manager_send_interrupt(&mgr));
    TEST_ASSERT_EQUAL(0, fcntl(fds[1], F_GETFL) & O_NONBLOCK);

    pthread_mutex_destroy(&mgr.plugins[0].ipc_lock);
    close(fds[0]);
    close(fds[1]);
}

/* A press while a request holds the lock reaches the plugin on the next
 * pump, with no further request. */
static void test_owed_interrupt_sent_by_pump(void) {
    int fds[2];
    TEST_ASSERT_EQUAL(0, pipe(fds));
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    PluginManager mgr;
    fake_plugin(&mgr, fds[1]);
    static char path[] = "fake";
    mgr.plugins[0].path = path;

    pthread_mutex_lock(&mgr.plugins[0].ipc_lock);
    TEST_ASSERT_EQUAL(0, plugin_manager_send_interrupt(&mgr));
    pthread_mutex_unlock(&mgr.plugins[0].ipc_lock);
    char buf[256] = {0};
    TEST_ASSERT_EQUAL(-1, read(fds[0], buf, sizeof(buf) - 1));

    plugin_manager_pump(&mgr);
    TEST_ASSERT_EQUAL((ssize_t)strlen(INTERRUPT_LINE), read(fds[0], buf, sizeof(buf) - 1));
    TEST_ASSERT_EQUAL_STRING(INTERRUPT_LINE, buf);
    plugin_manager_pump(&mgr);
    TEST_ASSERT_EQUAL(-1, read(fds[0], buf, sizeof(buf) - 1));

    pthread_mutex_destroy(&mgr.plugins[0].ipc_lock);
    close(fds[0]);
    close(fds[1]);
}

static char notify_home[256];

/* A plugin named notifier whose tool `talk` sends a status, an input and a
 * notice before its reply and another input after it, `later` replies and
 * then sets a status, and `die` sets a status, replies and exits. */
static void start_notifier(PluginManager *mgr) {
    strcpy(notify_home, "/tmp/scaffold_plugin_notify_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(notify_home));
    app_home_init(notify_home);
    char *dir = join_path(notify_home, "plugins");
    mkdir(dir, 0755);
    char *path = join_path(dir, "notifier");
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("#!/bin/bash\n"
          "n() { echo '{\"jsonrpc\":\"2.0\",\"method\":\"'$1'\",\"params\":{\"text\":\"'$2'\"}}'; }\n"
          "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
          "while IFS= read -r line; do\n"
          "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
          "  case \"$line\" in\n"
          "    *'\"method\":\"initialize\"'*) reply '{\"name\":\"notifier\",\"version\":\"1.0.0\",\"hooks\":[],"
          "\"tools\":[{\"name\":\"talk\",\"description\":\"d\",\"parameters\":[]},"
          "{\"name\":\"later\",\"description\":\"d\",\"parameters\":[]},"
          "{\"name\":\"die\",\"description\":\"d\",\"parameters\":[]}]}' ;;\n"
          "    *'\"name\":\"talk\"'*) n status/set during; n input/submit first; n notice hello;"
          " printf '%s\\n%s\\n' '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"success\":true,\"result\":\"talked\"}}'"
          " '{\"jsonrpc\":\"2.0\",\"method\":\"input/submit\",\"params\":{\"text\":\"second\"}}' ;;\n"
          "    *'\"name\":\"later\"'*) reply '{\"success\":true,\"result\":\"ok\"}'; sleep 0.1; n status/set idle ;;\n"
          "    *'\"name\":\"die\"'*) n status/set dying; reply '{\"success\":true,\"result\":\"ok\"}'; exit 0 ;;\n"
          "    *'\"method\":\"shutdown\"'*) reply '{}'; exit 0 ;;\n"
          "  esac\n"
          "done\n", f);
    fclose(f);
    chmod(path, 0755);
    free(path);
    free(dir);

    plugin_manager_init(mgr);
    TEST_ASSERT_EQUAL(1, plugin_manager_discover(mgr));
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(mgr, NULL));
    TEST_ASSERT_EQUAL(1, mgr->plugins[0].initialized);
}

static void stop_notifier(PluginManager *mgr) {
    plugin_manager_disable_input(mgr);
    plugin_manager_shutdown_all(mgr);
    char *dir = join_path(notify_home, "plugins");
    char *path = join_path(dir, "notifier");
    unlink(path);
    rmdir(dir);
    rmdir(notify_home);
    free(path);
    free(dir);
}

static void run_tool(PluginManager *mgr, const char *name, const char *expect) {
    ToolCall call = { .id = "1", .name = (char *)name, .arguments = "{}" };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL(0, plugin_manager_execute_tool(mgr, &call, &result));
    TEST_ASSERT_EQUAL_STRING(expect, result.result);
    free(result.tool_call_id);
    free(result.result);
}

/* Waits up to 50 ms for a plugin's stdout to become readable. */
static void wait_readable(PluginManager *mgr) {
    fd_set set;
    FD_ZERO(&set);
    int fds[MAX_PLUGINS];
    int n = plugin_manager_fds(mgr, fds, MAX_PLUGINS);
    int max_fd = -1;
    for (int k = 0; k < n; k++) {
        FD_SET(fds[k], &set);
        if (fds[k] > max_fd) max_fd = fds[k];
    }
    struct timeval tv = {0, 50000};
    select(max_fd + 1, &set, NULL, NULL, &tv);
}

/* Lines a plugin sends unasked while a request waits are handled, and the
 * reply still answers the request. */
static void test_notifications_mid_request_routed(void) {
    PluginManager mgr;
    start_notifier(&mgr);
    plugin_manager_enable_input(&mgr);

    run_tool(&mgr, "plugin_notifier_talk", "talked");

    char status[256];
    plugin_manager_format_status(&mgr, status, sizeof(status));
    TEST_ASSERT_EQUAL_STRING("during", status);
    char *first = plugin_manager_take_input(&mgr);
    TEST_ASSERT_EQUAL_STRING("first", first);
    /* The line after the reply may arrive with it or after it. */
    char *second = NULL;
    for (int i = 0; i < 100 && !second; i++) {
        wait_readable(&mgr);
        plugin_manager_pump(&mgr);
        second = plugin_manager_take_input(&mgr);
    }
    TEST_ASSERT_EQUAL_STRING("second", second);
    TEST_ASSERT_NULL(plugin_manager_take_input(&mgr));
    free(first);
    free(second);

    stop_notifier(&mgr);
}

static void test_input_dropped_unless_enabled(void) {
    PluginManager mgr;
    start_notifier(&mgr);

    run_tool(&mgr, "plugin_notifier_talk", "talked");
    TEST_ASSERT_NULL(plugin_manager_take_input(&mgr));

    stop_notifier(&mgr);
}

static int pump_until_status(PluginManager *mgr, const char *want) {
    char status[256] = "";
    for (int i = 0; i < 100; i++) {
        wait_readable(mgr);
        plugin_manager_pump(mgr);
        plugin_manager_format_status(mgr, status, sizeof(status));
        if (strcmp(status, want) == 0) return 1;
    }
    return 0;
}

static void test_idle_pump_reads_notification(void) {
    PluginManager mgr;
    start_notifier(&mgr);

    run_tool(&mgr, "plugin_notifier_later", "ok");
    TEST_ASSERT_TRUE(pump_until_status(&mgr, "idle"));

    stop_notifier(&mgr);
}

static void test_status_cleared_when_plugin_exits(void) {
    PluginManager mgr;
    start_notifier(&mgr);

    run_tool(&mgr, "plugin_notifier_die", "ok");
    char status[256];
    plugin_manager_format_status(&mgr, status, sizeof(status));
    TEST_ASSERT_EQUAL_STRING("dying", status);
    TEST_ASSERT_TRUE(pump_until_status(&mgr, ""));

    stop_notifier(&mgr);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_interrupt_written_to_plugin);
    RUN_TEST(test_interrupt_dropped_when_pipe_full);
    RUN_TEST(test_owed_interrupt_sent_by_pump);
    RUN_TEST(test_notifications_mid_request_routed);
    RUN_TEST(test_input_dropped_unless_enabled);
    RUN_TEST(test_idle_pump_reads_notification);
    RUN_TEST(test_status_cleared_when_plugin_exits);

    RUN_TEST(test_init_zeroes);
    RUN_TEST(test_init_null);
    RUN_TEST(test_discover_missing_dir);
    RUN_TEST(test_discover_empty_dir);
    RUN_TEST(test_discover_finds_executables);
    RUN_TEST(test_discover_skips_hidden);
    RUN_TEST(test_discover_skips_symlinks);
    RUN_TEST(test_shutdown_empty);
    RUN_TEST(test_shutdown_null);
    RUN_TEST(test_shutdown_one_null);
    RUN_TEST(test_shutdown_one_out_of_bounds);
    RUN_TEST(test_shutdown_one_uninitialized);
    RUN_TEST(test_send_request_bad_fds);
    RUN_TEST(test_execute_tool_no_manager);
    RUN_TEST(test_execute_tool_not_plugin_name);
    RUN_TEST(test_get_plugins_dir);

    RUN_TEST(test_validate_name_valid);
    RUN_TEST(test_validate_name_null);
    RUN_TEST(test_validate_name_empty);
    RUN_TEST(test_validate_name_with_underscore);
    RUN_TEST(test_validate_name_with_slash);
    RUN_TEST(test_validate_name_too_long);
    RUN_TEST(test_check_alive_not_initialized);
    RUN_TEST(test_check_alive_null);
    RUN_TEST(test_check_alive_dead_pid);
    RUN_TEST(test_validate_name_rejects_special_chars);
    RUN_TEST(test_validate_name_must_start_with_letter);

    return UNITY_END();
}
