#include "unity/unity.h"
#include "plugin/plugin_manager.h"
#include "plugin/plugin_protocol.h"
#include "util/app_home.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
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
 * then sets a status, `await` blocks until the host sends it a line and then
 * replies, and `die` sets a status, replies and exits. */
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
          "{\"name\":\"await\",\"description\":\"d\",\"parameters\":[]},"
          "{\"name\":\"die\",\"description\":\"d\",\"parameters\":[]}]}' ;;\n"
          "    *'\"name\":\"talk\"'*) n status/set during; n input/submit first; n notice hello;"
          " printf '%s\\n%s\\n' '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"success\":true,\"result\":\"talked\"}}'"
          " '{\"jsonrpc\":\"2.0\",\"method\":\"input/submit\",\"params\":{\"text\":\"second\"}}' ;;\n"
          "    *'\"name\":\"later\"'*) reply '{\"success\":true,\"result\":\"ok\"}'; sleep 0.1; n status/set idle ;;\n"
          "    *'\"name\":\"await\"'*) n notice waiting; if read -r hostline; then reply '{\"success\":true,\"result\":\"got\"}'; else reply '{\"success\":false,\"result\":\"eof\"}'; fi ;;\n"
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

typedef struct {
    PluginManager *mgr;
    const char *line;
    int delay_ms;
} NotifyArgs;

static void *notify_after_delay(void *arg) {
    NotifyArgs *a = arg;
    struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)a->delay_ms * 1000000L};
    nanosleep(&ts, NULL);
    plugin_manager_notify(a->mgr, "notifier", a->line);
    return NULL;
}

/* A notification the host queues while a request is in flight reaches the
 * plugin without waiting for the request to end: a plugin that blocks on its
 * stdin mid-request (as the media plugin does while it waits for media/ready
 * to open a view for a snapshot) is not left waiting for its own reply. */
static void test_notification_flushed_mid_request(void) {
    PluginManager mgr;
    start_notifier(&mgr);
    plugin_manager_enable_input(&mgr);

    NotifyArgs args = {.mgr = &mgr, .line = "{\"jsonrpc\":\"2.0\",\"method\":\"notice\",\"params\":{\"text\":\"go\"}}", .delay_ms = 100};
    pthread_t thread;
    TEST_ASSERT_EQUAL(0, pthread_create(&thread, NULL, notify_after_delay, &args));

    run_tool(&mgr, "plugin_notifier_await", "got");

    pthread_join(thread, NULL);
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

/* --- Media route hook and overlong lines --- */

static int g_media_calls;
static int g_media_dropped;
static size_t g_media_len;
static char g_media_head[PLUGIN_LINE_PREFIX_MAX + 1];

static void reset_media_hook(void) {
    g_media_calls = 0;
    g_media_dropped = 0;
    g_media_len = 0;
    g_media_head[0] = '\0';
}

static void test_media_hook(const char *plugin_name, const char *line, int dropped) {
    (void)plugin_name;
    g_media_calls++;
    g_media_dropped = dropped;
    g_media_len = strlen(line);
    snprintf(g_media_head, sizeof(g_media_head), "%s", line);
}

/* A plugin that declares the media capability and writes lines far over
 * PLUGIN_MAX_RESPONSE_BYTES before answering the request: huge9 writes a 9 MiB
 * media line, overmedia an 11 MB media line, overplain 11 MB of plain text. */
static void start_bigtalk(PluginManager *mgr, char *home) {
    strcpy(home, "/tmp/scaffold_plugin_big_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_init(home);
    char *dir = join_path(home, "plugins");
    mkdir(dir, 0755);
    char *path = join_path(dir, "bigtalk");
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("#!/bin/bash\n"
          "while IFS= read -r line; do\n"
          "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
          "  case \"$line\" in\n"
          "    *'\"method\":\"initialize\"'*)\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"bigtalk\",\"version\":\"1.0.0\",\"capabilities\":{\"media\":{\"status\":\"ready\"}},\"hooks\":[],\"tools\":[]}}' ;;\n"
          "    *'\"method\":\"huge9\"'*)\n"
          "      printf '{\"jsonrpc\":\"2.0\",\"method\":\"media/frame\",\"params\":{\"view\":\"v9\",\"frame\":1,\"png\":\"'\n"
          "      head -c 9000000 /dev/zero | tr '\\0' 'A'\n"
          "      printf '\"}}\\n'\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"ok\":true}}' ;;\n"
          "    *'\"method\":\"overmedia\"'*)\n"
          "      printf '{\"jsonrpc\":\"2.0\",\"method\":\"media/frame\",\"params\":{\"view\":\"v7\",\"frame\":3,\"png\":\"'\n"
          "      head -c 11000000 /dev/zero | tr '\\0' 'A'\n"
          "      printf '\"}}\\n'\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"ok\":true}}' ;;\n"
          "    *'\"method\":\"overplain\"'*)\n"
          "      head -c 11000000 /dev/zero | tr '\\0' 'a'\n"
          "      printf '\\n'\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"ok\":true}}' ;;\n"
          "    *'\"method\":\"ping\"'*)\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"pong\":true}}' ;;\n"
          "    *'\"method\":\"shutdown\"'*)\n"
          "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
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

static void stop_bigtalk(PluginManager *mgr, const char *home) {
    plugin_manager_shutdown_all(mgr);
    char *dir = join_path(home, "plugins");
    char *path = join_path(dir, "bigtalk");
    char *cfg = join_path(home, "config.json");
    unlink(path);
    unlink(cfg);
    rmdir(dir);
    rmdir(home);
    free(cfg);
    free(path);
    free(dir);
}

static void bigtalk_request(PluginManager *mgr, const char *method) {
    char req[128];
    snprintf(req, sizeof(req),
             "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":{},\"id\":0}", method);
    char *response = NULL;
    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr->plugins[0], req, 0, 0, &response));
    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_NOT_NULL(strstr(response, "\"ok\":true"));
    free(response);
}

static void bigtalk_ping(PluginManager *mgr) {
    char *response = NULL;
    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr->plugins[0],
        "{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"params\":{},\"id\":0}", 0, 0, &response));
    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_NOT_NULL(strstr(response, "\"pong\":true"));
    free(response);
}

/* The reader's cap is the full PLUGIN_MAX_RESPONSE_BYTES, so a 9 MiB line
 * reaches the media route. */
static void test_media_line_up_to_cap_delivered(void) {
    char home[256];
    PluginManager mgr;
    start_bigtalk(&mgr, home);
    plugin_manager_set_media_route(test_media_hook);
    reset_media_hook();

    bigtalk_request(&mgr, "huge9");

    TEST_ASSERT_EQUAL(1, g_media_calls);
    TEST_ASSERT_EQUAL(0, g_media_dropped);
    TEST_ASSERT_TRUE(g_media_len > 9000000);
    TEST_ASSERT_EQUAL(1, plugin_manager_media_capable(&mgr, "bigtalk"));
    TEST_ASSERT_EQUAL(0, plugin_manager_media_capable(&mgr, "nope"));
    TEST_ASSERT_EQUAL(0, plugin_manager_media_capable(NULL, "bigtalk"));
    TEST_ASSERT_EQUAL(0, strncmp(g_media_head, PLUGIN_MEDIA_NOTIFY_PREFIX,
                                 strlen(PLUGIN_MEDIA_NOTIFY_PREFIX)));
    TEST_ASSERT_NOT_NULL(strstr(g_media_head, "\"view\":\"v9\""));
    TEST_ASSERT_EQUAL(1, plugin_check_alive(&mgr.plugins[0]));
    bigtalk_ping(&mgr);

    plugin_manager_set_media_route(NULL);
    stop_bigtalk(&mgr, home);
}

/* A media line over the cap is dropped, resynced at its newline, and its
 * captured prefix (naming the view) reaches the media route. */
static void test_overlong_media_line_reported_with_view(void) {
    char home[256];
    PluginManager mgr;
    start_bigtalk(&mgr, home);
    plugin_manager_set_media_route(test_media_hook);
    reset_media_hook();

    bigtalk_request(&mgr, "overmedia");

    TEST_ASSERT_EQUAL(1, g_media_calls);
    TEST_ASSERT_EQUAL(1, g_media_dropped);
    TEST_ASSERT_EQUAL_size_t(PLUGIN_LINE_PREFIX_MAX, g_media_len);
    TEST_ASSERT_EQUAL(0, strncmp(g_media_head, PLUGIN_MEDIA_NOTIFY_PREFIX,
                                 strlen(PLUGIN_MEDIA_NOTIFY_PREFIX)));
    TEST_ASSERT_NOT_NULL(strstr(g_media_head, "\"view\":\"v7\""));
    TEST_ASSERT_NOT_NULL(strstr(g_media_head, "\"frame\":3"));
    TEST_ASSERT_EQUAL(1, plugin_check_alive(&mgr.plugins[0]));
    bigtalk_ping(&mgr);

    plugin_manager_set_media_route(NULL);
    stop_bigtalk(&mgr, home);
}

/* An overlong non-media line is dropped and the reader resyncs; nothing is
 * routed and the connection stays usable. */
static void test_overlong_plain_line_resyncs(void) {
    char home[256];
    PluginManager mgr;
    start_bigtalk(&mgr, home);
    plugin_manager_set_media_route(test_media_hook);
    reset_media_hook();

    bigtalk_request(&mgr, "overplain");

    TEST_ASSERT_EQUAL(0, g_media_calls);
    TEST_ASSERT_EQUAL(1, plugin_check_alive(&mgr.plugins[0]));
    bigtalk_ping(&mgr);

    plugin_manager_set_media_route(NULL);
    stop_bigtalk(&mgr, home);
}

/* --- Host-to-plugin outbox --- */

static char g_outbox_home[256];
static char g_outbox_log[300];
static char g_outbox_sentinel[300];

/* A plugin that handles initialize, then does not read its stdin until the
 * sentinel file exists; every other line it reads is appended to the log. */
static void start_staller(PluginManager *mgr) {
    strcpy(g_outbox_home, "/tmp/scaffold_plugin_outbox_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_outbox_home));
    app_home_init(g_outbox_home);
    snprintf(g_outbox_log, sizeof(g_outbox_log), "/tmp/scaffold_outbox_log_%d", (int)getpid());
    snprintf(g_outbox_sentinel, sizeof(g_outbox_sentinel), "/tmp/scaffold_outbox_go_%d",
             (int)getpid());
    unlink(g_outbox_log);
    unlink(g_outbox_sentinel);

    char *dir = join_path(g_outbox_home, "plugins");
    mkdir(dir, 0755);
    char *path = join_path(dir, "staller");
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
            "#!/bin/bash\n"
            "while IFS= read -r line; do\n"
            "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*)\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"staller\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}'\n"
            "      while [ ! -f '%s' ]; do sleep 0.01; done ;;\n"
            "    *'\"method\":\"shutdown\"'*)\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
            "    *) printf '%%s\\n' \"$line\" >> '%s' ;;\n"
            "  esac\n"
            "done\n",
            g_outbox_sentinel, g_outbox_log);
    fclose(f);
    chmod(path, 0755);
    free(path);
    free(dir);

    plugin_manager_init(mgr);
    TEST_ASSERT_EQUAL(1, plugin_manager_discover(mgr));
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(mgr, NULL));
    TEST_ASSERT_EQUAL(1, mgr->plugins[0].initialized);
}

static void remove_staller_files(void) {
    char *dir = join_path(g_outbox_home, "plugins");
    char *path = join_path(dir, "staller");
    char *cfg = join_path(g_outbox_home, "config.json");
    unlink(path);
    unlink(cfg);
    rmdir(dir);
    rmdir(g_outbox_home);
    unlink(g_outbox_log);
    unlink(g_outbox_sentinel);
    free(cfg);
    free(path);
    free(dir);
}

static void stop_staller(PluginManager *mgr) {
    plugin_manager_shutdown_all(mgr);
    remove_staller_files();
}

static void touch_sentinel(void) {
    FILE *f = fopen(g_outbox_sentinel, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
}

static int outbox_log_lines(void) {
    FILE *f = fopen(g_outbox_log, "r");
    if (!f) return 0;
    int lines = 0, c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '\n') lines++;
    }
    fclose(f);
    return lines;
}

static int pump_until_lines(PluginManager *mgr, int want) {
    for (int i = 0; i < 500; i++) {
        plugin_manager_pump(mgr);
        if (outbox_log_lines() >= want) return 1;
        usleep(10000);
    }
    return 0;
}

/* Lines for one (view, method) coalesce in place to the newest; other lines
 * keep their order and none is dropped. */
static void test_outbox_coalesces_and_keeps_order(void) {
    PluginManager mgr;
    start_staller(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_media_capable(&mgr, "staller"));

    char line[256];
    for (int frame = 1; frame <= 10; frame++) {
        snprintf(line, sizeof(line),
                 "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"v1\","
                 "\"frame\":%d,\"shown\":true,\"credit\":true}}", frame);
        TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "staller", line));
    }
    const char *activities[] = {"v1", "v2", "v3"};
    for (int i = 0; i < 3; i++) {
        snprintf(line, sizeof(line),
                 "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"%s\","
                 "\"activity\":\"hidden\"}}", activities[i]);
        TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "staller", line));
    }
    TEST_ASSERT_EQUAL(-1, plugin_manager_notify(&mgr, "nope", line));
    TEST_ASSERT_EQUAL(-1, plugin_manager_notify(NULL, "staller", line));
    TEST_ASSERT_EQUAL(-1, plugin_manager_notify(&mgr, "staller", "not json"));

    touch_sentinel();
    TEST_ASSERT_TRUE(pump_until_lines(&mgr, 4));
    TEST_ASSERT_EQUAL(4, outbox_log_lines());

    static const char *expected[] = {
        "\"method\":\"media/ack\",\"params\":{\"view\":\"v1\",\"frame\":10,",
        "\"method\":\"media/activity\",\"params\":{\"view\":\"v1\",",
        "\"method\":\"media/activity\",\"params\":{\"view\":\"v2\",",
        "\"method\":\"media/activity\",\"params\":{\"view\":\"v3\",",
    };
    FILE *f = fopen(g_outbox_log, "r");
    TEST_ASSERT_NOT_NULL(f);
    char buf[1024];
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_NOT_NULL(fgets(buf, sizeof(buf), f));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, expected[i]), buf);
    }
    fclose(f);

    stop_staller(&mgr);
}

/* media/input lines are ordered user events: two keys for the same view are
 * both delivered (never coalesced), while an ack still supersedes a queued
 * ack for that view. */
static void test_outbox_keeps_every_media_input(void) {
    PluginManager mgr;
    start_staller(&mgr);
    char line[256];
    static const char *keys[] = {"a", "b", "return"};
    for (int i = 0; i < 3; i++) {
        snprintf(line, sizeof(line),
                 "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"key\","
                 "\"key\":\"%s\",\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}",
                 keys[i]);
        TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "staller", line));
    }
    for (int frame = 1; frame <= 3; frame++) {
        snprintf(line, sizeof(line),
                 "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"v1\",\"frame\":%d,"
                 "\"shown\":true,\"credit\":true}}",
                 frame);
        TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "staller", line));
    }
    touch_sentinel();
    TEST_ASSERT_TRUE(pump_until_lines(&mgr, 4));
    TEST_ASSERT_EQUAL(4, outbox_log_lines());
    static const char *expected[] = {
        "\"kind\":\"key\",\"key\":\"a\"",
        "\"kind\":\"key\",\"key\":\"b\"",
        "\"kind\":\"key\",\"key\":\"return\"",
        "\"method\":\"media/ack\",\"params\":{\"view\":\"v1\",\"frame\":3,",
    };
    FILE *f = fopen(g_outbox_log, "r");
    TEST_ASSERT_NOT_NULL(f);
    char buf[1024];
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_NOT_NULL(fgets(buf, sizeof(buf), f));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, expected[i]), buf);
    }
    fclose(f);
    stop_staller(&mgr);
}

/* A full pipe keeps the head queued; once the plugin reads, every line is
 * delivered in order. */
static void test_outbox_retries_full_pipe(void) {
    PluginManager mgr;
    start_staller(&mgr);
    enum { N = 120 };
    char pad[900];
    memset(pad, 'x', sizeof(pad) - 1);
    pad[sizeof(pad) - 1] = '\0';
    for (int i = 0; i < N; i++) {
        char line[1200];
        snprintf(line, sizeof(line),
                 "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"v%d\","
                 "\"frame\":%d,\"shown\":true,\"credit\":true,\"pad\":\"%s\"}}",
                 i, i, pad);
        TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "staller", line));
    }

    /* The first flush fills the pipe; the rest stays queued for later pumps. */
    TEST_ASSERT_EQUAL(N, mgr.plugins[0].outbox_count);
    plugin_manager_pump(&mgr);
    TEST_ASSERT_TRUE(mgr.plugins[0].outbox_count > 0);
    TEST_ASSERT_TRUE(mgr.plugins[0].outbox_count < N);
    TEST_ASSERT_EQUAL(0, outbox_log_lines());

    touch_sentinel();
    TEST_ASSERT_TRUE(pump_until_lines(&mgr, N));
    TEST_ASSERT_EQUAL(N, outbox_log_lines());

    FILE *f = fopen(g_outbox_log, "r");
    TEST_ASSERT_NOT_NULL(f);
    char buf[2048];
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_NOT_NULL(fgets(buf, sizeof(buf), f));
        char want[64];
        snprintf(want, sizeof(want), "\"view\":\"v%d\"", i);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, want), buf);
        snprintf(want, sizeof(want), "\"frame\":%d,", i);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(buf, want), buf);
    }
    fclose(f);

    stop_staller(&mgr);
}

/* A plugin that closed its stdin makes the next queued write fail with EPIPE:
 * the channel is dead and takes no more lines. */
static void test_outbox_dead_channel_on_epipe(void) {
    char home[] = "/tmp/scaffold_plugin_epipe_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(home));
    app_home_init(home);
    char marker[300];
    snprintf(marker, sizeof(marker), "/tmp/scaffold_plugin_closer_%d", (int)getpid());
    unlink(marker);
    char *dir = join_path(home, "plugins");
    mkdir(dir, 0755);
    char *path = join_path(dir, "closer");
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
            "#!/bin/bash\n"
            "while IFS= read -r line; do\n"
            "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*)\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"closer\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}' ;;\n"
            "    *'\"method\":\"closeread\"'*)\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"ok\":true}}'\n"
            "      exec 0<&-\n"
            "      touch '%s'\n"
            "      sleep 5\n"
            "      exit 0 ;;\n"
            "  esac\n"
            "done\n",
            marker);
    fclose(f);
    chmod(path, 0755);
    free(path);
    free(dir);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(1, plugin_manager_discover(&mgr));
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL(1, mgr.plugins[0].initialized);

    char *response = NULL;
    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr.plugins[0],
        "{\"jsonrpc\":\"2.0\",\"method\":\"closeread\",\"params\":{},\"id\":0}", 0, 0, &response));
    free(response);
    for (int i = 0; i < 300 && access(marker, F_OK) != 0; i++) usleep(10000);
    TEST_ASSERT_EQUAL(0, access(marker, F_OK));

    const char *line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"v1\","
                       "\"frame\":1,\"shown\":true,\"credit\":true}}";
    TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "closer", line));
    plugin_manager_pump(&mgr);
    TEST_ASSERT_EQUAL(-1, plugin_manager_notify(&mgr, "closer", line));

    plugin_manager_shutdown_all(&mgr);
    dir = join_path(home, "plugins");
    path = join_path(dir, "closer");
    char *cfg = join_path(home, "config.json");
    unlink(marker);
    unlink(path);
    unlink(cfg);
    rmdir(dir);
    rmdir(home);
    free(cfg);
    free(path);
    free(dir);
}

/* --- A long outbox line is written in parts --- */

static char g_sink_home[256];
static char g_sink_log[300];
static char g_sink_sentinel[300];

/* Answers initialize, then does not read stdin until the sentinel exists, and
 * copies every line it reads to the log. It leaves each line to the shell, so
 * a very long notification is cheap to drain. */
static void start_pipesink(PluginManager *mgr) {
    strcpy(g_sink_home, "/tmp/scaffold_plugin_sink_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_sink_home));
    app_home_init(g_sink_home);
    snprintf(g_sink_log, sizeof(g_sink_log), "/tmp/scaffold_sink_log_%d", (int)getpid());
    snprintf(g_sink_sentinel, sizeof(g_sink_sentinel), "/tmp/scaffold_sink_go_%d", (int)getpid());
    unlink(g_sink_log);
    unlink(g_sink_sentinel);

    char *dir = join_path(g_sink_home, "plugins");
    mkdir(dir, 0755);
    char *path = join_path(dir, "pipesink");
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f,
            "#!/bin/bash\n"
            "while IFS= read -r line; do\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*)\n"
            "      id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"pipesink\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}'\n"
            "      while [ ! -f '%s' ]; do sleep 0.01; done ;;\n"
            "    *'\"method\":\"shutdown\"'*)\n"
            "      id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
            "    *) printf '%%s\\n' \"$line\" >> '%s' ;;\n"
            "  esac\n"
            "done\n",
            g_sink_sentinel, g_sink_log);
    fclose(f);
    chmod(path, 0755);
    free(path);
    free(dir);

    plugin_manager_init(mgr);
    TEST_ASSERT_EQUAL(1, plugin_manager_discover(mgr));
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(mgr, NULL));
    TEST_ASSERT_EQUAL(1, mgr->plugins[0].initialized);
}

static void remove_pipesink_files(void) {
    char *dir = join_path(g_sink_home, "plugins");
    char *path = join_path(dir, "pipesink");
    unlink(path);
    rmdir(dir);
    rmdir(g_sink_home);
    unlink(g_sink_log);
    unlink(g_sink_sentinel);
    free(path);
    free(dir);
}

static size_t file_size(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return (size_t)st.st_size;
}

static void touch_sink_sentinel(void) {
    FILE *f = fopen(g_sink_sentinel, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
}

/* A line longer than the pipe's capacity goes out in parts: the queued head
 * keeps the number of bytes written, the rest follows on later pumps, and the
 * plugin reads the whole line intact, once. */
static void test_outbox_partial_write_completes_line(void) {
    PluginManager mgr;
    start_pipesink(&mgr);

    enum { PAD = 300 * 1024 };
    size_t cap = (size_t)PAD + 256;
    char *line = malloc(cap);
    char *pad = malloc((size_t)PAD + 1);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_NOT_NULL(pad);
    memset(pad, 'x', PAD);
    pad[PAD] = '\0';
    int n = snprintf(line, cap,
                     "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"big\","
                     "\"frame\":1,\"shown\":true,\"credit\":true,\"pad\":\"%s\"}}",
                     pad);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < cap);
    size_t len = (size_t)n;

    TEST_ASSERT_EQUAL(0, plugin_manager_notify(&mgr, "pipesink", line));

    /* The plugin is not reading yet, so the pipe takes only part of the line. */
    plugin_manager_pump(&mgr);
    TEST_ASSERT_EQUAL(1, mgr.plugins[0].outbox_count);
    TEST_ASSERT_TRUE(mgr.plugins[0].outbox[0].written > 0);
    TEST_ASSERT_TRUE(mgr.plugins[0].outbox[0].written < len);
    TEST_ASSERT_EQUAL_size_t(0, file_size(g_sink_log));

    /* Once it reads, the rest follows and the line arrives whole. */
    touch_sink_sentinel();
    for (int i = 0; i < 1000; i++) {
        plugin_manager_pump(&mgr);
        if (mgr.plugins[0].outbox_count == 0 && file_size(g_sink_log) >= len + 1) break;
        usleep(10000);
    }
    TEST_ASSERT_EQUAL(0, mgr.plugins[0].outbox_count);
    TEST_ASSERT_EQUAL_size_t(len + 1, file_size(g_sink_log));

    char *got = malloc(len + 2);
    TEST_ASSERT_NOT_NULL(got);
    FILE *f = fopen(g_sink_log, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t nr = fread(got, 1, len + 1, f);
    fclose(f);
    TEST_ASSERT_EQUAL_size_t(len + 1, nr);
    TEST_ASSERT_EQUAL('\n', got[len]);
    got[len] = '\0';
    TEST_ASSERT_EQUAL_STRING(line, got);

    free(got);
    free(pad);
    free(line);
    plugin_manager_shutdown_all(&mgr);
    remove_pipesink_files();
}

/* --- Notify racing a shutdown --- */

typedef struct {
    PluginManager *mgr;
    int stop;
    int queued;
    int refused;
    int other;
} notify_racer_t;

static void *notify_racer(void *arg) {
    notify_racer_t *r = arg;
    const char *line =
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"race\","
        "\"activity\":\"hidden\"}}";
    while (!__atomic_load_n(&r->stop, __ATOMIC_SEQ_CST)) {
        int rc = plugin_manager_notify(r->mgr, "staller", line);
        if (rc == 0) __atomic_add_fetch(&r->queued, 1, __ATOMIC_SEQ_CST);
        else if (rc == -1) __atomic_add_fetch(&r->refused, 1, __ATOMIC_SEQ_CST);
        else __atomic_add_fetch(&r->other, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

/* plugin_manager_notify() on another thread while the plugin is shut down:
 * the lookup holds events_lock, so every call is queued or refused and none
 * touches a freed manifest. */
static void test_outbox_notify_races_shutdown(void) {
    PluginManager mgr;
    start_staller(&mgr);
    touch_sentinel(); /* the staller reads stdin again, so it answers shutdown */

    notify_racer_t racer = { .mgr = &mgr };
    pthread_t thread;
    TEST_ASSERT_EQUAL(0, pthread_create(&thread, NULL, notify_racer, &racer));
    for (int i = 0; i < 500 && __atomic_load_n(&racer.queued, __ATOMIC_SEQ_CST) == 0; i++) {
        plugin_manager_pump(&mgr);
        usleep(1000);
    }
    TEST_ASSERT_TRUE(__atomic_load_n(&racer.queued, __ATOMIC_SEQ_CST) > 0);

    plugin_manager_shutdown_one(&mgr, 0);
    __atomic_store_n(&racer.stop, 1, __ATOMIC_SEQ_CST);
    TEST_ASSERT_EQUAL(0, pthread_join(thread, NULL));
    TEST_ASSERT_EQUAL(0, racer.other);
    TEST_ASSERT_TRUE(racer.queued + racer.refused > 0);

    const char *line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\","
                       "\"params\":{\"view\":\"race\",\"activity\":\"hidden\"}}";
    TEST_ASSERT_EQUAL(-1, plugin_manager_notify(&mgr, "staller", line));

    plugin_manager_shutdown_all(&mgr);
    remove_staller_files();
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    UNITY_BEGIN();

    RUN_TEST(test_interrupt_written_to_plugin);
    RUN_TEST(test_interrupt_dropped_when_pipe_full);
    RUN_TEST(test_owed_interrupt_sent_by_pump);
    RUN_TEST(test_notifications_mid_request_routed);
    RUN_TEST(test_notification_flushed_mid_request);
    RUN_TEST(test_input_dropped_unless_enabled);
    RUN_TEST(test_idle_pump_reads_notification);
    RUN_TEST(test_status_cleared_when_plugin_exits);
    RUN_TEST(test_media_line_up_to_cap_delivered);
    RUN_TEST(test_overlong_media_line_reported_with_view);
    RUN_TEST(test_overlong_plain_line_resyncs);
    RUN_TEST(test_outbox_coalesces_and_keeps_order);
    RUN_TEST(test_outbox_keeps_every_media_input);
    RUN_TEST(test_outbox_retries_full_pipe);
    RUN_TEST(test_outbox_dead_channel_on_epipe);
    RUN_TEST(test_outbox_partial_write_completes_line);
    RUN_TEST(test_outbox_notify_races_shutdown);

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
