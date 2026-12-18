/* Ctrl+C during /speak turn-on, while synthesis is in flight, through the slash-command path, the plugin
 * manager and the real out/plugins/speak binary. The endpoint is a socket that accepts and never answers. */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "agent/session.h"
#include "plugin/plugin_manager.h"
#include "ui/slash_commands.h"
#include "util/app_home.h"
#include "util/interrupt.h"
#include <arpa/inet.h>
#include <ftw.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_BIN "out/plugins/speak"

static char g_tmp[PATH_MAX];
static char g_stdin_log[PATH_MAX + 32];
static char g_play_log[PATH_MAX + 32];
static AgentSession g_session;
static char g_saved_path[8192];
static char g_saved_home[PATH_MAX];
static char g_saved_tmpdir[PATH_MAX];
static int g_had_tmpdir;

static int g_listen_fd = -1;
static int g_port;
static pthread_t g_server;
static int g_server_started;
static volatile int g_stop;
static volatile int g_connections;
static volatile int g_request_seen;
static volatile int g_first_closed;

/* Accepts connections, reads each request, never answers, and notes when the first client hangs up. */
static void *serve(void *arg) {
    (void)arg;
    int first = 1;
    while (!g_stop) {
        struct pollfd lp = {.fd = g_listen_fd, .events = POLLIN};
        if (poll(&lp, 1, 50) <= 0) continue;
        int fd = accept(g_listen_fd, NULL, NULL);
        if (fd < 0) continue;
        __atomic_add_fetch(&g_connections, 1, __ATOMIC_SEQ_CST);
        char buf[4096];
        size_t used = 0;
        int seen = 0;
        for (;;) {
            struct pollfd p = {.fd = fd, .events = POLLIN};
            if (g_stop || poll(&p, 1, 50) < 0) break;
            if (!(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(fd, buf + (used < sizeof(buf) - 1 ? used : 0), sizeof(buf) - 1 - (used < sizeof(buf) - 1 ? used : 0));
            if (n <= 0) {
                if (first) __atomic_store_n(&g_first_closed, 1, __ATOMIC_SEQ_CST);
                break;
            }
            used += (size_t)n;
            buf[used < sizeof(buf) ? used : sizeof(buf) - 1] = '\0';
            if (!seen && strstr(buf, "\r\n\r\n")) {
                seen = 1;
                if (first) __atomic_store_n(&g_request_seen, 1, __ATOMIC_SEQ_CST);
            }
        }
        close(fd);
        first = 0;
    }
    return NULL;
}

static void start_server(void) {
    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(g_listen_fd >= 0);
    int one = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = 0};
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    TEST_ASSERT_EQUAL_INT(0, bind(g_listen_fd, (struct sockaddr *)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL_INT(0, listen(g_listen_fd, 4));
    socklen_t alen = sizeof(addr);
    TEST_ASSERT_EQUAL_INT(0, getsockname(g_listen_fd, (struct sockaddr *)&addr, &alen));
    g_port = ntohs(addr.sin_port);
    g_stop = 0;
    g_connections = g_request_seen = g_first_closed = 0;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&g_server, NULL, serve, NULL));
    g_server_started = 1;
}

static void stop_server(void) {
    g_stop = 1;
    if (g_server_started) pthread_join(g_server, NULL);
    g_server_started = 0;
    if (g_listen_fd >= 0) close(g_listen_fd);
    g_listen_fd = -1;
}

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

static void write_file(const char *path, const char *text, int mode) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(text, f);
    fclose(f);
    chmod(path, (mode_t)mode);
}

static void fake_player(const char *name) {
    char path[PATH_MAX * 2], body[PATH_MAX * 2];
    snprintf(path, sizeof(path), "%s/bin/%s", g_tmp, name);
    snprintf(body, sizeof(body), "#!/bin/bash\necho \"play $1\" >> '%s'\ntrap 'exit 0' TERM\nsleep 30 & wait\n", g_play_log);
    write_file(path, body, 0755);
}

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    strcpy(g_tmp, "/tmp/test_speak_cancel_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_tmp));
    char path[PATH_MAX * 2];
    const char *subdirs[] = {"bin", "plugins", ".local", ".local/scaffold"};
    for (size_t i = 0; i < sizeof(subdirs) / sizeof(subdirs[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", g_tmp, subdirs[i]);
        TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0755));
    }
    snprintf(g_stdin_log, sizeof(g_stdin_log), "%s/plugin-stdin.log", g_tmp);
    snprintf(g_play_log, sizeof(g_play_log), "%s/play.log", g_tmp);
    fake_player("paplay");
    fake_player("pw-play");
    fake_player("afplay");

    char real[PATH_MAX];
    TEST_ASSERT_NOT_NULL(realpath(PLUGIN_BIN, real));
    char wrapper[PATH_MAX * 2 + 256];
    snprintf(wrapper, sizeof(wrapper), "#!/bin/bash\nexec 3<&0\nexec '%s' < <(tee -a '%s' <&3)\n", real, g_stdin_log);
    snprintf(path, sizeof(path), "%s/plugins/speak", g_tmp);
    write_file(path, wrapper, 0755);

    start_server();
    char conf[256];
    snprintf(conf, sizeof(conf), "endpoint=http://127.0.0.1:%d/v1/audio/speech\nmax_time=25\n", g_port);
    snprintf(path, sizeof(path), "%s/.local/scaffold/speak.conf", g_tmp);
    write_file(path, conf, 0644);

    const char *p = getenv("PATH");
    snprintf(g_saved_path, sizeof(g_saved_path), "%s", p ? p : "/usr/bin:/bin");
    const char *h = getenv("HOME");
    snprintf(g_saved_home, sizeof(g_saved_home), "%s", h ? h : "");
    const char *t = getenv("TMPDIR");
    g_had_tmpdir = t != NULL;
    snprintf(g_saved_tmpdir, sizeof(g_saved_tmpdir), "%s", t ? t : "");
    char newpath[PATH_MAX + 8192];
    snprintf(newpath, sizeof(newpath), "%s/bin:%s", g_tmp, g_saved_path);
    setenv("PATH", newpath, 1);
    setenv("HOME", g_tmp, 1);
    setenv("TMPDIR", g_tmp, 1);
    app_home_init(g_tmp);
}

void tearDown(void) {
    PluginManager *mgr = &g_session.plugin_manager;
    for (int i = 0; i < mgr->count; i++) {
        if (mgr->plugins[i].pid > 0) {
            kill(-mgr->plugins[i].pid, SIGKILL);
            waitpid(mgr->plugins[i].pid, NULL, 0);
        }
    }
    plugin_manager_shutdown_all(mgr);
    slash_commands_cleanup();
    interrupt_clear();
    stop_server();
    setenv("PATH", g_saved_path, 1);
    if (g_saved_home[0]) setenv("HOME", g_saved_home, 1);
    if (g_had_tmpdir) setenv("TMPDIR", g_saved_tmpdir, 1);
    else unsetenv("TMPDIR");
    app_home_cleanup();
    nftw(g_tmp, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
}

static int file_has(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static int wait_until(int (*cond)(void), int ms) {
    for (int i = 0; i < ms / 10; i++) {
        if (cond()) return 1;
        usleep(10000);
    }
    return cond();
}

static int request_seen(void) { return __atomic_load_n(&g_request_seen, __ATOMIC_SEQ_CST); }
static int first_closed(void) { return __atomic_load_n(&g_first_closed, __ATOMIC_SEQ_CST); }
static int cancel_logged(void) { return file_has(g_stdin_log, "\"method\":\"notifications/cancelled\""); }

/* Raises the interrupt once the plugin's speaker child has sent its request. */
static void *ctrl_c_when_request_seen(void *arg) {
    (void)arg;
    wait_until(request_seen, 10000);
    interrupt_handler_trigger();
    return NULL;
}

static void hook_continues(PluginProcess *plugin, const char *method, const char *params) {
    char req[512];
    snprintf(req, sizeof(req), "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s,\"id\":0}", method, params);
    char *response = NULL;
    TEST_ASSERT_EQUAL_INT(0, plugin_send_stamped_request(plugin, req, 5000, 1, &response));
    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(response, "\"action\":\"continue\""), response);
    free(response);
}

void test_ctrl_c_during_turn_on_synthesis(void) {
    memset(&g_session, 0, sizeof(g_session));
    PluginManager *mgr = &g_session.plugin_manager;
    plugin_manager_init(mgr);
    TEST_ASSERT_EQUAL_INT(1, plugin_manager_discover(mgr));
    TEST_ASSERT_EQUAL_INT(0, plugin_manager_start_all(mgr, NULL));
    TEST_ASSERT_EQUAL_INT(1, mgr->plugins[0].initialized);
    slash_commands_init(&g_session);
    PluginProcess *plugin = &mgr->plugins[0];
    char speaker_dir[PATH_MAX + 64];
    snprintf(speaker_dir, sizeof(speaker_dir), "%s/scaffold-speak-%d", g_tmp, (int)plugin->pid);

    pthread_t ctrl_c;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&ctrl_c, NULL, ctrl_c_when_request_seen, NULL));
    int rc = slash_command_dispatch("/speak", &g_session);
    pthread_join(ctrl_c, NULL);
    interrupt_clear();
    TEST_ASSERT_TRUE_MESSAGE(request_seen(), "synthesis was never in flight");
    TEST_ASSERT_EQUAL_INT(-2, rc);

    /* The plugin answers the next request, so it has handled the cancellation. */
    hook_continues(plugin, "hook/post_user_input", "{\"message\":\"next\"}");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(cancel_logged, 3000), "the plugin got no notifications/cancelled");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(first_closed, 5000), "synthesis was not aborted");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(g_play_log, F_OK), "\"Speech on.\" was played");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(speaker_dir, F_OK), "the speaker directory was left behind");

    /* Speech stayed off: a final answer starts no speaker, which would keep its directory while it waits. */
    hook_continues(plugin, "hook/post_llm_response", "{\"text\":\"Hello there.\",\"tool_calls\":[]}");
    hook_continues(plugin, "hook/turn_end", "{\"status\":\"completed\"}");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(speaker_dir, F_OK), "a final answer started a speaker");
    TEST_ASSERT_EQUAL_INT(1, __atomic_load_n(&g_connections, __ATOMIC_SEQ_CST));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(g_play_log, F_OK), "something was played");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_ctrl_c_during_turn_on_synthesis);
    return UNITY_END();
}
