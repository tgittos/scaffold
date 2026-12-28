/* speak plugin driven over stdio, with fake players and a mock speech endpoint. */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "mock_api_server.h"
#include <cJSON.h>
#include <cosmo.h>
#include <errno.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_PATH "out/plugins/speak"
#define SPEAK_PORT 18903
#define DEAD_PORT 18904
#define MAX_PLAYERS 16

static MockAPIServer g_server;
static MockAPIResponse g_resp[1];
static char g_orig_path[4096];
static char g_fixtures[PATH_MAX];
static char g_tmp[PATH_MAX];
static char g_fake_log[PATH_MAX + 32];
static char g_pid_file[PATH_MAX + 32];
static char g_secs_file[PATH_MAX + 32];
static char g_speak_log[PATH_MAX + 64];
static pid_t g_plugin;

static char *speech_cb(const char *body, void *data) {
    (void)data;
    cJSON *json = cJSON_Parse(body);
    const cJSON *input = cJSON_GetObjectItem(json, "input");
    FILE *f = fopen(g_fake_log, "a");
    if (f) {
        fprintf(f, "post %s\n", cJSON_IsString(input) ? input->valuestring : "");
        fclose(f);
    }
    cJSON_Delete(json);
    return strdup("RIFF");
}

static void respond_ok(void) {
    g_resp[0].response_code = 200;
    g_resp[0].response_body = NULL;
    g_resp[0].callback = speech_cb;
}

static void respond_boom(void) {
    g_resp[0].response_code = 500;
    g_resp[0].response_body = "boom";
    g_resp[0].callback = NULL;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *buf = calloc(1, 65536);
    fread(buf, 1, 65535, f);
    fclose(f);
    return buf;
}

static int file_has(const char *path, const char *needle) {
    char *s = read_file(path);
    int found = s && strstr(s, needle);
    free(s);
    return found;
}

static int file_has_within(const char *path, const char *needle, int ms) {
    long end = now_ms() + ms;
    do {
        if (file_has(path, needle)) return 1;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static void set_play_secs(int secs) {
    FILE *f = fopen(g_secs_file, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, "%d", secs);
    fclose(f);
}

/* Players orphaned by a killed speaker are reparented here (a subreaper). */
static int pid_gone_within(pid_t pid, int ms) {
    long end = now_ms() + ms;
    do {
        waitpid(pid, NULL, WNOHANG);
        if (kill(pid, 0) != 0 && errno == ESRCH) return 1;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

/* The fake player's pid once it has written its pid file, else 0. */
static pid_t wait_player(int ms) {
    long end = now_ms() + ms;
    do {
        char *s = read_file(g_pid_file);
        pid_t pid = s && strchr(s, '\n') ? (pid_t)atoi(s) : 0;
        free(s);
        if (pid > 0) return pid;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static int rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw;
    remove(path);
    return 0;
}

/* --- Plugin process --- */

typedef struct {
    pid_t pid;
    int in_fd;
    int out_fd;
    int next_id;
} Plugin;

static int read_line(int fd, char *buf, size_t size, int timeout_ms) {
    size_t used = 0;
    long deadline = now_ms() + timeout_ms;
    while (used + 1 < size) {
        long left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, (int)left) <= 0) return -1;
        char c;
        if (read(fd, &c, 1) <= 0) return -1;
        if (c == '\n') {
            buf[used] = '\0';
            return (int)used;
        }
        buf[used++] = c;
    }
    return -1;
}

static void plugin_start_path(Plugin *p, const char *path) {
    int in_pipe[2], out_pipe[2];
    TEST_ASSERT_EQUAL(0, pipe(in_pipe));
    TEST_ASSERT_EQUAL(0, pipe(out_pipe));
    pid_t pid = fork();
    TEST_ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        setenv("PATH", path, 1);
        execl(PLUGIN_PATH, PLUGIN_PATH, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    g_plugin = pid;
    p->pid = pid;
    p->in_fd = in_pipe[1];
    p->out_fd = out_pipe[0];
    p->next_id = 1;
}

static void plugin_start(Plugin *p) {
    char path[8192];
    snprintf(path, sizeof(path), "%s:%s", g_fixtures, g_orig_path);
    plugin_start_path(p, path);
}

static int plugin_send(Plugin *p, const char *method, const char *params) {
    char req[1024];
    int id = p->next_id++;
    int n = snprintf(req, sizeof(req), "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s,\"id\":%d}\n",
                     method, params, id);
    TEST_ASSERT_EQUAL(n, write(p->in_fd, req, (size_t)n));
    return id;
}

/* The next reply, which must carry id and arrive within max_ms. Caller deletes. */
static cJSON *plugin_recv(Plugin *p, int id, int max_ms) {
    char reply[4096];
    TEST_ASSERT_TRUE_MESSAGE(read_line(p->out_fd, reply, sizeof(reply), max_ms) >= 0,
                             "plugin did not reply in time");
    cJSON *j = cJSON_Parse(reply);
    TEST_ASSERT_NOT_NULL(j);
    TEST_ASSERT_EQUAL_INT(id, cJSON_GetObjectItem(j, "id")->valueint);
    return j;
}

static cJSON *plugin_call(Plugin *p, const char *method, const char *params, int max_ms) {
    int id = plugin_send(p, method, params);
    return plugin_recv(p, id, max_ms);
}

static void plugin_init(Plugin *p) {
    cJSON *r = plugin_call(p, "initialize", "{\"protocol_version\":2,\"mode\":\"repl\"}", 1000);
    TEST_ASSERT_EQUAL_STRING("speak", cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "name")->valuestring);
    cJSON_Delete(r);
}

static void assert_continue(cJSON *r) {
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_EQUAL_STRING("continue", cJSON_GetObjectItem(result, "action")->valuestring);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(result, "text"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(result, "message"));
}

static void hook(Plugin *p, const char *name, const char *params) {
    char method[64];
    snprintf(method, sizeof(method), "hook/%s", name);
    cJSON *r = plugin_call(p, method, params, 500);
    assert_continue(r);
    cJSON_Delete(r);
}

static void answer(Plugin *p, const char *text) {
    char params[512];
    snprintf(params, sizeof(params), "{\"text\":\"%s\",\"tool_calls\":[]}", text);
    hook(p, "post_llm_response", params);
}

/* /speak with args; returns the result object's "output" or "error" (whichever is set) in buf. */
static const char *speak_cmd(Plugin *p, const char *args, const char *field, char *buf, size_t len, int max_ms) {
    char params[256];
    snprintf(params, sizeof(params), "{\"name\":\"speak\",\"args\":\"%s\"}", args);
    cJSON *r = plugin_call(p, "command/execute", params, max_ms);
    const cJSON *v = cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), field);
    snprintf(buf, len, "%s", cJSON_IsString(v) ? v->valuestring : "<missing>");
    cJSON_Delete(r);
    return buf;
}

static void speech_on(Plugin *p) {
    char buf[256];
    TEST_ASSERT_EQUAL_STRING("Speech on. Answers will be read aloud.", speak_cmd(p, "", "output", buf, sizeof(buf), 5000));
    remove(g_pid_file);
}

static int wait_exit(pid_t pid, int ms) {
    long end = now_ms() + ms;
    int status;
    do {
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    } while (now_ms() < end);
    return -1;
}

static void plugin_reap(Plugin *p) {
    close(p->in_fd);
    close(p->out_fd);
    if (wait_exit(p->pid, 2000) == -1) {
        kill(p->pid, SIGKILL);
        waitpid(p->pid, NULL, 0);
        TEST_FAIL_MESSAGE("plugin did not exit");
    }
}

static void plugin_stop(Plugin *p) {
    cJSON *r = plugin_call(p, "shutdown", "{}", 1000);
    cJSON_Delete(r);
    plugin_reap(p);
}

static void playing(Plugin *p, pid_t *player) {
    plugin_start(p);
    plugin_init(p);
    speech_on(p);
    set_play_secs(30);
    answer(p, "Hello.");
    *player = wait_player(3000);
    TEST_ASSERT_NOT_EQUAL(0, *player);
}

/* speak.conf pointing at port, plus extra lines. */
static void write_conf(int port, const char *extra) {
    char conf[PATH_MAX + 64];
    snprintf(conf, sizeof(conf), "%s/.local/scaffold/speak.conf", g_tmp);
    FILE *f = fopen(conf, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, "endpoint=http://127.0.0.1:%d/v1/audio/speech\nmax_time=5\n%s", port, extra);
    fclose(f);
}

/* The speak.log line ending in reason must start with a "YYYY-MM-DD HH:MM:SS " local timestamp. */
static void assert_stamped_log_line(const char *reason) {
    char *log = read_file(g_speak_log);
    TEST_ASSERT_NOT_NULL_MESSAGE(log, "no speak.log");
    char needle[512];
    snprintf(needle, sizeof(needle), "%s\n", reason);
    char *hit = strstr(log, needle);
    TEST_ASSERT_NOT_NULL_MESSAGE(hit, log);
    char *line = hit;
    while (line > log && line[-1] != '\n') line--;
    TEST_ASSERT_EQUAL_INT_MESSAGE(20, (int)(hit - line), log);
    const char *shape = "dddd-dd-dd dd:dd:dd ";
    for (int i = 0; i < 20; i++) {
        int ok = shape[i] == 'd' ? (line[i] >= '0' && line[i] <= '9') : line[i] == shape[i];
        TEST_ASSERT_TRUE_MESSAGE(ok, log);
    }
    free(log);
}

static void speak_dir(pid_t plugin, char *buf, size_t len) {
    snprintf(buf, len, "%s/scaffold-speak-%d", g_tmp, (int)plugin);
}

/* The next hook's reply proves the previous one is fully handled; a speaker child, once started, keeps
 * <tmp>/scaffold-speak-<plugin pid> until it is reaped, which the 30 s fake playback prevents. */
static void assert_not_speaking(Plugin *p) {
    hook(p, "turn_end", "{\"status\":\"completed\"}");
    char dir[PATH_MAX + 64];
    speak_dir(p->pid, dir, sizeof(dir));
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(dir, F_OK), "a speaker was started");
}

void setUp(void) {
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/test_speak_plugin_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_tmp));
    snprintf(g_fake_log, sizeof(g_fake_log), "%s/fake.log", g_tmp);
    snprintf(g_pid_file, sizeof(g_pid_file), "%s/player.pid", g_tmp);
    snprintf(g_secs_file, sizeof(g_secs_file), "%s/play.secs", g_tmp);
    snprintf(g_speak_log, sizeof(g_speak_log), "%s/.local/scaffold/logs/speak.log", g_tmp);
    char conf_dir[PATH_MAX + 32];
    snprintf(conf_dir, sizeof(conf_dir), "%s/.local", g_tmp);
    mkdir(conf_dir, 0700);
    snprintf(conf_dir, sizeof(conf_dir), "%s/.local/scaffold", g_tmp);
    mkdir(conf_dir, 0700);
    write_conf(SPEAK_PORT, "");
    setenv("HOME", g_tmp, 1);
    setenv("TMPDIR", g_tmp, 1);
    setenv("FAKE_LOG", g_fake_log, 1);
    setenv("FAKE_PID_FILE", g_pid_file, 1);
    setenv("FAKE_PLAY_SECS_FILE", g_secs_file, 1);
    setenv("FAKE_PLAY_SECS", "0", 1);
    respond_ok();
}

void tearDown(void) {
    if (g_plugin > 0 && waitpid(g_plugin, NULL, WNOHANG) == 0) {
        kill(g_plugin, SIGKILL);
        waitpid(g_plugin, NULL, 0);
    }
    g_plugin = 0;
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    nftw(g_tmp, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
}

/* speak_mode with on; the result object's "success" and "result" fields. */
static void speak_mode_call(Plugin *p, int on, int *success, char *buf, size_t len) {
    char params[128];
    snprintf(params, sizeof(params), "{\"name\":\"speak_mode\",\"arguments\":{\"on\":%s}}", on ? "true" : "false");
    cJSON *r = plugin_call(p, "tool/execute", params, 5000);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    *success = cJSON_IsTrue(cJSON_GetObjectItem(result, "success"));
    const cJSON *v = cJSON_GetObjectItem(result, "result");
    snprintf(buf, len, "%s", cJSON_IsString(v) ? v->valuestring : "<missing>");
    cJSON_Delete(r);
}

/* The dynamic_context context_enhance returns for ctx; buf receives it. */
static void enhanced_context(Plugin *p, const char *ctx, char *buf, size_t len) {
    char params[512];
    snprintf(params, sizeof(params), "{\"user_message\":\"hi\",\"dynamic_context\":\"%s\"}", ctx);
    cJSON *r = plugin_call(p, "hook/context_enhance", params, 500);
    assert_continue(r);
    const cJSON *v = cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "dynamic_context");
    snprintf(buf, len, "%s", cJSON_IsString(v) ? v->valuestring : "<missing>");
    cJSON_Delete(r);
}

#define LINE_ON "Speak mode is on: your final answer is read aloud, so keep it short and avoid tables, code blocks and long lists."
#define LINE_OFF "Speak mode is off. The speak_mode tool turns it on."

static void test_context_enhance_reports_state(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[512];
    enhanced_context(&p, "Existing.", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Existing.\n" LINE_OFF, buf);
    enhanced_context(&p, "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(LINE_OFF, buf);
    speech_on(&p);
    enhanced_context(&p, "Existing.", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Existing.\n" LINE_ON, buf);
    plugin_stop(&p);
}

static void test_speak_mode_tool_on_off(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[512];
    int ok;
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"speak_mode\":\"on\"}", buf);
    enhanced_context(&p, "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(LINE_ON, buf);
    speak_mode_call(&p, 0, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"speak_mode\":\"off\"}", buf);
    enhanced_context(&p, "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(LINE_OFF, buf);
    plugin_stop(&p);
}

static void test_speak_mode_tool_on_plays_no_confirmation(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[256];
    int ok;
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_FALSE(file_has(g_fake_log, "play "));
    set_play_secs(30);
    answer(&p, "Hello.");
    TEST_ASSERT_TRUE(file_has_within(g_fake_log, "post Hello.\n", 2000));
    TEST_ASSERT_NOT_EQUAL(0, wait_player(3000));
    plugin_stop(&p);
}

static void test_speak_mode_tool_off_stops_playback(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    char buf[256];
    int ok;
    speak_mode_call(&p, 0, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived speak_mode off");
    plugin_stop(&p);
}

static void test_speak_mode_tool_on_failure(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    write_conf(DEAD_PORT, "");
    char buf[256];
    int ok;
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_STRING("speech failed: Couldn't connect to server (http://127.0.0.1:18904/v1/audio/speech)", buf);
    enhanced_context(&p, "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING(LINE_OFF, buf);
    write_conf(SPEAK_PORT, "");
    set_play_secs(30);
    answer(&p, "Hello");
    assert_not_speaking(&p);
    plugin_stop(&p);
}

/* A listening socket that never accepts still completes a TCP connect. */
static void test_speak_mode_tool_on_silent_server(void) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(DEAD_PORT)};
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    TEST_ASSERT_EQUAL_INT(0, bind(srv, (struct sockaddr *)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL_INT(0, listen(srv, 4));
    write_conf(DEAD_PORT, "");
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[256];
    int ok;
    long start = now_ms();
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(now_ms() - start < 3000);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"speak_mode\":\"on\"}", buf);
    plugin_stop(&p);
    close(srv);
}

static void test_speak_mode_tool_idempotent(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[256];
    int ok;
    speak_mode_call(&p, 0, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"speak_mode\":\"off\"}", buf);
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    write_conf(DEAD_PORT, "");
    speak_mode_call(&p, 1, &ok, buf, sizeof(buf));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"speak_mode\":\"on\"}", buf);
    plugin_stop(&p);
}

/* --- Tests --- */

static void test_manifest(void) {
    Plugin p;
    plugin_start(&p);
    cJSON *r = plugin_call(&p, "initialize", "{\"protocol_version\":2}", 1000);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_EQUAL_STRING("speak", cJSON_GetObjectItem(result, "name")->valuestring);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetObjectItem(result, "protocol_version")->valueint);
    TEST_ASSERT_TRUE(cJSON_IsString(cJSON_GetObjectItem(result, "version")));

    cJSON *cmds = cJSON_GetObjectItem(result, "commands");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(cmds));
    cJSON *cmd = cJSON_GetArrayItem(cmds, 0);
    TEST_ASSERT_EQUAL_STRING("speak", cJSON_GetObjectItem(cmd, "name")->valuestring);
    TEST_ASSERT_EQUAL_STRING("Read answers aloud (stop: silence the current one)",
                             cJSON_GetObjectItem(cmd, "description")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cmd, "turn")));
    TEST_ASSERT_EQUAL_INT(30000, cJSON_GetObjectItem(cmd, "timeout_ms")->valueint);

    cJSON *hooks = cJSON_GetObjectItem(result, "hooks");
    TEST_ASSERT_EQUAL_INT(4, cJSON_GetArraySize(hooks));
    TEST_ASSERT_EQUAL_STRING("post_llm_response", cJSON_GetArrayItem(hooks, 0)->valuestring);
    TEST_ASSERT_EQUAL_STRING("post_user_input", cJSON_GetArrayItem(hooks, 1)->valuestring);
    TEST_ASSERT_EQUAL_STRING("turn_end", cJSON_GetArrayItem(hooks, 2)->valuestring);
    TEST_ASSERT_EQUAL_STRING("context_enhance", cJSON_GetArrayItem(hooks, 3)->valuestring);

    cJSON *tools = cJSON_GetObjectItem(result, "tools");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(tools));
    cJSON *tool = cJSON_GetArrayItem(tools, 0);
    TEST_ASSERT_EQUAL_STRING("speak_mode", cJSON_GetObjectItem(tool, "name")->valuestring);
    TEST_ASSERT_EQUAL_STRING("Turn speak mode on or off. When on, your final answers are read aloud.",
                             cJSON_GetObjectItem(tool, "description")->valuestring);
    cJSON *params = cJSON_GetObjectItem(tool, "parameters");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(params));
    cJSON *on = cJSON_GetArrayItem(params, 0);
    TEST_ASSERT_EQUAL_STRING("on", cJSON_GetObjectItem(on, "name")->valuestring);
    TEST_ASSERT_EQUAL_STRING("boolean", cJSON_GetObjectItem(on, "type")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(on, "required")));
    cJSON_Delete(r);
    plugin_stop(&p);
}

static void test_refuses_older_protocol(void) {
    const char *old_hosts[] = {"{\"protocol_version\":1}", "{}"};
    for (int i = 0; i < 2; i++) {
        Plugin p;
        plugin_start(&p);
        cJSON *r = plugin_call(&p, "initialize", old_hosts[i], 1000);
        TEST_ASSERT_NULL(cJSON_GetObjectItem(r, "result"));
        TEST_ASSERT_EQUAL_STRING("needs a newer scaffold (plugin protocol 2); run scaffold --update",
                                 cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "error"), "message")));
        cJSON_Delete(r);
        plugin_stop(&p);
    }
}

static void test_off_by_default(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    set_play_secs(30);
    answer(&p, "Hello");
    assert_not_speaking(&p);
    plugin_stop(&p);
}

static void test_speak_on(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    TEST_ASSERT_TRUE(file_has(g_fake_log, "post Speech on.\n"));
    plugin_stop(&p);
}

static void test_speak_on_failure_stays_off(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    respond_boom();
    char buf[256];
    speak_cmd(&p, "", "error", buf, sizeof(buf), 5000);
    TEST_ASSERT_EQUAL_STRING("speech failed: HTTP 500: boom", buf);
    respond_ok();
    set_play_secs(30);
    answer(&p, "Hello");
    assert_not_speaking(&p);
    plugin_stop(&p);
}

static void test_speaks_final_answers_only(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    set_play_secs(30);
    hook(&p, "post_llm_response", "{\"text\":\"Checking.\",\"tool_calls\":[{\"name\":\"shell\",\"arguments\":\"{}\"}]}");
    assert_not_speaking(&p);
    answer(&p, "Hello **world**");
    TEST_ASSERT_TRUE(file_has_within(g_fake_log, "post Hello world\n", 2000));
    plugin_stop(&p);
}

static void test_hook_answers_before_playback(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    set_play_secs(5);
    long start = now_ms();
    answer(&p, "Hello.");
    TEST_ASSERT_TRUE(now_ms() - start < 500);
    plugin_stop(&p);
}

static void test_user_input_stops_playback(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    hook(&p, "post_user_input", "{\"message\":\"next\"}");
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived post_user_input");
    plugin_stop(&p);
}

static void test_turn_end_interrupted_stops(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    hook(&p, "turn_end", "{\"status\":\"completed\"}");
    TEST_ASSERT_EQUAL_INT(0, kill(player, 0));
    hook(&p, "turn_end", "{\"status\":\"interrupted\"}");
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived an interrupted turn");
    plugin_stop(&p);
}

static void test_speak_stop_keeps_on(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    char buf[256];
    TEST_ASSERT_EQUAL_STRING("Stopped.", speak_cmd(&p, "stop", "output", buf, sizeof(buf), 1000));
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived /speak stop");
    set_play_secs(0);
    answer(&p, "Again.");
    TEST_ASSERT_TRUE(file_has_within(g_fake_log, "post Again.\n", 2000));
    plugin_stop(&p);
}

static void test_speak_toggle_and_usage(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[256];
    speech_on(&p);
    TEST_ASSERT_EQUAL_STRING("Speech off.", speak_cmd(&p, "  ", "output", buf, sizeof(buf), 1000));
    set_play_secs(30);
    answer(&p, "Hello");
    assert_not_speaking(&p);
    TEST_ASSERT_EQUAL_STRING("usage: /speak [stop]", speak_cmd(&p, "bogus", "error", buf, sizeof(buf), 1000));
    TEST_ASSERT_EQUAL_STRING("Stopped.", speak_cmd(&p, " stop ", "output", buf, sizeof(buf), 1000));
    plugin_stop(&p);
}

static void test_speak_on_missing_tools(void) {
    if (IsXnu()) TEST_IGNORE_MESSAGE("macOS always has afplay");
    char empty[PATH_MAX + 32];
    snprintf(empty, sizeof(empty), "%s/empty", g_tmp);
    TEST_ASSERT_EQUAL_INT(0, mkdir(empty, 0700));
    Plugin p;
    plugin_start_path(&p, empty);
    plugin_init(&p);
    char buf[256];
    TEST_ASSERT_EQUAL_STRING("speech needs paplay (pulseaudio-utils) or pw-play (pipewire-bin)",
                             speak_cmd(&p, "", "error", buf, sizeof(buf), 1000));
    TEST_ASSERT_FALSE(file_has(g_fake_log, "post"));
    set_play_secs(30);
    answer(&p, "Hello");
    assert_not_speaking(&p);
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(g_speak_log, F_OK), "a speaker ran and logged");
    plugin_stop(&p);
}

static void test_speak_on_abandoned(void) {
    set_play_secs(30);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    int speak_id = plugin_send(&p, "command/execute", "{\"name\":\"speak\",\"args\":\"\"}");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, wait_player(3000), "turn-on playback did not start");
    int hook_id = plugin_send(&p, "hook/post_llm_response", "{\"text\":\"Hello\",\"tool_calls\":[]}");
    cJSON *r = plugin_recv(&p, speak_id, 1000);
    TEST_ASSERT_EQUAL_STRING("speech abandoned",
                             cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "error")->valuestring);
    cJSON_Delete(r);
    r = plugin_recv(&p, hook_id, 500);
    assert_continue(r);
    cJSON_Delete(r);
    assert_not_speaking(&p);
    pid_t player = wait_player(0);
    if (player) TEST_ASSERT_TRUE(pid_gone_within(player, 1000));
    plugin_stop(&p);
}

/* Pids from the fake log's play lines, in order. */
static int played_pids(pid_t *pids, int max) {
    char *log = read_file(g_fake_log);
    int n = 0;
    for (char *line = log; line && *line && n < max;) {
        char *nl = strchr(line, '\n');
        if (strncmp(line, "play ", 5) == 0) {
            char *sp = strrchr(line, ' ');
            if (sp && (!nl || sp < nl)) pids[n++] = (pid_t)atoi(sp + 1);
        }
        line = nl ? nl + 1 : NULL;
    }
    free(log);
    return n;
}

/* The pid on the first play line after marker in the fake log, else 0. */
static pid_t wait_play_after(const char *marker, int ms) {
    long end = now_ms() + ms;
    do {
        char *log = read_file(g_fake_log);
        const char *m = log ? strstr(log, marker) : NULL;
        const char *play = m ? strstr(m, "play ") : NULL;
        const char *nl = play ? strchr(play, '\n') : NULL;
        pid_t pid = 0;
        if (nl) {
            const char *sp = nl;
            while (sp > play && sp[-1] != ' ') sp--;
            pid = (pid_t)atoi(sp);
        }
        free(log);
        if (pid > 0) return pid;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static void test_rapid_answers_leave_one_player(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    set_play_secs(30);
    answer(&p, "One.");
    answer(&p, "Two.");
    answer(&p, "Three.");
    pid_t newest = wait_play_after("post Three.\n", 3000);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, newest, "the third answer never played");

    pid_t pids[MAX_PLAYERS];
    int n = played_pids(pids, MAX_PLAYERS);
    int alive = 0;
    for (int i = 0; i < n; i++) {
        if (pids[i] == newest) {
            alive += kill(pids[i], 0) == 0;
        } else {
            TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(pids[i], 1000), "an older player survived");
        }
    }
    TEST_ASSERT_EQUAL_INT(1, alive);
    plugin_stop(&p);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(newest, 1000), "player outlived shutdown");
}

static void test_hook_after_failed_answer_still_answers(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    respond_boom();
    answer(&p, "Hello.");
    TEST_ASSERT_TRUE(file_has_within(g_speak_log, "HTTP 500: boom\n", 2000));
    assert_stamped_log_line("HTTP 500: boom");
    respond_ok();
    long start = now_ms();
    answer(&p, "Again.");
    TEST_ASSERT_TRUE(now_ms() - start < 500);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, wait_play_after("post Again.\n", 3000), "the next answer was not spoken");
    plugin_stop(&p);
}

static void test_stdin_eof_stops_playback(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    char dir[PATH_MAX + 64];
    speak_dir(p.pid, dir, sizeof(dir));
    TEST_ASSERT_EQUAL_INT(0, access(dir, F_OK));
    plugin_reap(&p);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived stdin EOF");
    TEST_ASSERT_EQUAL_INT(-1, access(dir, F_OK));
}

static void test_sigterm_stops_playback(void) {
    Plugin p;
    pid_t player;
    playing(&p, &player);
    char dir[PATH_MAX + 64];
    speak_dir(p.pid, dir, sizeof(dir));
    TEST_ASSERT_EQUAL_INT(0, kill(p.pid, SIGTERM));
    int status = wait_exit(p.pid, 2000);
    TEST_ASSERT_TRUE_MESSAGE(status != -1, "plugin ignored SIGTERM");
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_INT(0, WEXITSTATUS(status));
    close(p.in_fd);
    close(p.out_fd);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived SIGTERM");
    TEST_ASSERT_EQUAL_INT(-1, access(dir, F_OK));
}

static void test_answer_setup_failure_logged(void) {
    char tmpdir[PATH_MAX + 32];
    snprintf(tmpdir, sizeof(tmpdir), "%s/t", g_tmp);
    TEST_ASSERT_EQUAL_INT(0, mkdir(tmpdir, 0700));
    setenv("TMPDIR", tmpdir, 1);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    TEST_ASSERT_EQUAL_INT(0, rmdir(tmpdir));
    answer(&p, "Hello.");
    char reason[128];
    snprintf(reason, sizeof(reason), "speech failed: %s\n", strerror(ENOENT));
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_speak_log, reason, 2000), "a failed speaker_start was not logged");
    plugin_stop(&p);
}

static void test_sigterm_during_turn_on(void) {
    set_play_secs(30);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    plugin_send(&p, "command/execute", "{\"name\":\"speak\",\"args\":\"\"}");
    pid_t player = wait_player(3000);
    TEST_ASSERT_NOT_EQUAL(0, player);
    long start = now_ms();
    TEST_ASSERT_EQUAL_INT(0, kill(p.pid, SIGTERM));
    int status = wait_exit(p.pid, 2000);
    long elapsed = now_ms() - start;
    close(p.in_fd);
    close(p.out_fd);
    char msg[64];
    snprintf(msg, sizeof(msg), "exit status %d after %ld ms", status, elapsed);
    TEST_ASSERT_TRUE_MESSAGE(status != -1 && elapsed < 2000, msg);
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_INT(0, WEXITSTATUS(status));
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "player outlived SIGTERM during turn-on");
}

static void test_unparseable_line(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    const char *bad = "{\"jsonrpc\":\"2.0\",\"id\": 41,\"method\":\"hook/turn_end\",\"params\":{\n";
    TEST_ASSERT_EQUAL((ssize_t)strlen(bad), write(p.in_fd, bad, strlen(bad)));
    cJSON *r = plugin_recv(&p, 41, 500);
    const cJSON *error = cJSON_GetObjectItem(r, "error");
    TEST_ASSERT_TRUE(cJSON_IsObject(error));
    TEST_ASSERT_EQUAL_INT(-32700, cJSON_GetObjectItem(error, "code")->valueint);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(r, "result"));
    cJSON_Delete(r);

    const char *junk = "not json at all\n";
    TEST_ASSERT_EQUAL((ssize_t)strlen(junk), write(p.in_fd, junk, strlen(junk)));
    hook(&p, "turn_end", "{\"status\":\"completed\"}");
    TEST_ASSERT_TRUE_MESSAGE(file_has(g_speak_log, "unparseable request: not json at all\n"), "junk line not logged");
    plugin_stop(&p);
}

static void test_connect_failure_names_endpoint(void) {
    write_conf(DEAD_PORT, "api_key=sk-secret-key\n");
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    char buf[512], want[256];
    snprintf(want, sizeof(want), "Couldn't connect to server (http://127.0.0.1:%d/v1/audio/speech)", DEAD_PORT);
    char expected[300];
    snprintf(expected, sizeof(expected), "speech failed: %s", want);
    TEST_ASSERT_EQUAL_STRING(expected, speak_cmd(&p, "", "error", buf, sizeof(buf), 5000));
    assert_stamped_log_line(want);
    TEST_ASSERT_FALSE(file_has(g_speak_log, "sk-secret-key"));
    plugin_stop(&p);
}

/* A malloc'd copy of the hook reply's "notice", or NULL when it has none. */
static char *hook_notice(Plugin *p, const char *name, const char *params) {
    char method[64];
    snprintf(method, sizeof(method), "hook/%s", name);
    cJSON *r = plugin_call(p, method, params, 500);
    assert_continue(r);
    const cJSON *n = cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "notice");
    char *copy = cJSON_IsString(n) ? strdup(n->valuestring) : NULL;
    cJSON_Delete(r);
    return copy;
}

static void test_failed_answer_notice_once(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    speech_on(&p);
    respond_boom();
    answer(&p, "Hello.");
    TEST_ASSERT_TRUE(file_has_within(g_speak_log, "HTTP 500: boom\n", 3000));
    const char *want = "last answer wasn't spoken: HTTP 500: boom";
    char *notice = hook_notice(&p, "post_user_input", "{\"text\":\"hi\"}");
    TEST_ASSERT_NOT_NULL_MESSAGE(notice, "no notice after a failed answer");
    TEST_ASSERT_EQUAL_STRING(want, notice);
    free(notice);
    notice = hook_notice(&p, "post_user_input", "{\"text\":\"hi\"}");
    TEST_ASSERT_NULL_MESSAGE(notice, "notice repeated");
    free(notice);
    plugin_stop(&p);
}

/* /speak with args; the whole result object. Caller deletes the reply. */
static cJSON *speak_reply(Plugin *p, const char *args) {
    char params[256];
    snprintf(params, sizeof(params), "{\"name\":\"speak\",\"args\":\"%s\"}", args);
    return plugin_call(p, "command/execute", params, 5000);
}

static void assert_notice(Plugin *p, const char *want) {
    cJSON *r = speak_reply(p, "");
    const cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_EQUAL_STRING("Speech on. Answers will be read aloud.", cJSON_GetObjectItem(result, "output")->valuestring);
    const cJSON *n = cJSON_GetObjectItem(result, "notice");
    if (want) {
        TEST_ASSERT_TRUE_MESSAGE(cJSON_IsString(n), "no notice");
        TEST_ASSERT_EQUAL_STRING(want, n->valuestring);
    } else {
        TEST_ASSERT_NULL_MESSAGE(n, "unexpected notice");
    }
    cJSON_Delete(r);
    remove(g_pid_file);
    char buf[64];
    TEST_ASSERT_EQUAL_STRING("Speech off.", speak_cmd(p, "", "output", buf, sizeof(buf), 5000));
}

static void test_config_long_line_discarded(void) {
    char extra[4300];
    int n = snprintf(extra, sizeof(extra), "api_key=");
    memset(extra + n, 'k', 3000);
    n += 3000;
    n += snprintf(extra + n, sizeof(extra) - (size_t)n, "SECRETTAIL\nspeed=2\nvoice=\n");
    write_conf(SPEAK_PORT, extra);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    assert_notice(&p, "speak.conf: line 3 too long; voice= rejected, keeping af_heart");
    char *log = read_file(g_speak_log);
    TEST_ASSERT_NOT_NULL(log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "SECRETTAIL"), "a fragment of the long line was logged");
    TEST_ASSERT_NULL_MESSAGE(strstr(log, "kkkkkkkk"), "a fragment of the long line was logged");
    free(log);
    plugin_stop(&p);
}

static void write_conf_raw(const char *extra, size_t len) {
    write_conf(SPEAK_PORT, "");
    char conf[PATH_MAX + 64];
    snprintf(conf, sizeof(conf), "%s/.local/scaffold/speak.conf", g_tmp);
    FILE *f = fopen(conf, "a");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL((size_t)len, fwrite(extra, 1, len, f));
    fclose(f);
}

/* A comment line of exactly len bytes, newline excluded. */
static void comment_line(char *out, size_t len) {
    out[0] = '#';
    memset(out + 1, 'x', len - 1);
}

static void test_config_line_length_boundary(void) {
    char extra[4096];
    size_t n;
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);

    comment_line(extra, 1023);
    n = 1023 + (size_t)snprintf(extra + 1023, sizeof(extra) - 1023, "\nvoice=zz\n");
    write_conf_raw(extra, n);
    assert_notice(&p, NULL);

    comment_line(extra, 1024);
    n = 1024 + (size_t)snprintf(extra + 1024, sizeof(extra) - 1024, "\nvoice=\n");
    write_conf_raw(extra, n);
    assert_notice(&p, "speak.conf: line 3 too long; voice= rejected, keeping af_heart");

    n = (size_t)snprintf(extra, sizeof(extra), "voice=\n");
    comment_line(extra + n, 1024);
    write_conf_raw(extra, n + 1024);
    assert_notice(&p, "speak.conf: voice= rejected, keeping af_heart; line 4 too long");

    n = (size_t)snprintf(extra, sizeof(extra), "voice=\n");
    comment_line(extra + n, 1023);
    write_conf_raw(extra, n + 1023);
    assert_notice(&p, "speak.conf: voice= rejected, keeping af_heart");
    plugin_stop(&p);
}

static void test_config_nul_byte_line(void) {
    const char extra[] = "voice=a\0b\nspeed=2\nvoice=\n";
    write_conf_raw(extra, sizeof(extra) - 1);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    assert_notice(&p, "speak.conf: line 3 has a NUL byte; voice= rejected, keeping af_heart");
    plugin_stop(&p);
}

static void test_config_notes_notice(void) {
    const char *bad = "speed=9\nbogus=1\napi_key=sk-secret-key\nspeed=zz\n";
    const char *want = "speak.conf: speed=9 rejected, keeping 1; unknown key bogus; speed=zz rejected, keeping 1";
    write_conf(SPEAK_PORT, bad);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    assert_notice(&p, want);
    assert_notice(&p, NULL);
    write_conf(SPEAK_PORT, "");
    assert_notice(&p, NULL);
    write_conf(SPEAK_PORT, bad);
    assert_notice(&p, want);
    TEST_ASSERT_TRUE(file_has(g_speak_log, "speak.conf: speed=9 rejected, keeping 1; unknown key bogus"));
    TEST_ASSERT_FALSE(file_has(g_speak_log, "sk-secret-key"));
    plugin_stop(&p);
}

static void send_cancel(Plugin *p, int request_id, const char *reason) {
    char line[256];
    int n = snprintf(line, sizeof(line),
                     "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":%d,\"reason\":\"%s\"}}\n",
                     request_id, reason);
    TEST_ASSERT_EQUAL((ssize_t)n, write(p->in_fd, line, (size_t)n));
}

static void test_cancel_notification_idle(void) {
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    send_cancel(&p, 99, "cancelled");
    send_cancel(&p, 100, "timeout");
    hook(&p, "turn_end", "{\"status\":\"completed\"}");
    TEST_ASSERT_FALSE_MESSAGE(file_has(g_speak_log, "unparseable"), "a notification was logged");
    TEST_ASSERT_EQUAL_INT_MESSAGE(-1, access(g_speak_log, F_OK), "a notification wrote speak.log");
    plugin_stop(&p);
}

static void test_cancel_notification_during_turn_on(void) {
    set_play_secs(30);
    Plugin p;
    plugin_start(&p);
    plugin_init(&p);
    int speak_id = plugin_send(&p, "command/execute", "{\"name\":\"speak\",\"args\":\"\"}");
    pid_t player = wait_player(3000);
    TEST_ASSERT_NOT_EQUAL(0, player);
    send_cancel(&p, speak_id, "cancelled");
    cJSON *r = plugin_recv(&p, speak_id, 1000);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "error"));
    cJSON_Delete(r);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone_within(player, 1000), "turn-on playback outlived the cancellation");
    answer(&p, "Hello.");
    assert_not_speaking(&p);
    TEST_ASSERT_EQUAL_INT(-1, access(g_speak_log, F_OK));
    plugin_stop(&p);
}

int main(void) {
    if (IsLinux()) prctl(PR_SET_CHILD_SUBREAPER, 1);
    signal(SIGPIPE, SIG_IGN);
    snprintf(g_orig_path, sizeof(g_orig_path), "%s", getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
    TEST_ASSERT_NOT_NULL(realpath("test/plugin/fixtures/speak", g_fixtures));

    g_resp[0].endpoint = "/v1/audio/speech";
    g_resp[0].method = "POST";
    respond_ok();
    g_server.port = SPEAK_PORT;
    g_server.responses = g_resp;
    g_server.response_count = 1;
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);

    UNITY_BEGIN();
    RUN_TEST(test_manifest);
    RUN_TEST(test_refuses_older_protocol);
    RUN_TEST(test_context_enhance_reports_state);
    RUN_TEST(test_speak_mode_tool_on_off);
    RUN_TEST(test_speak_mode_tool_on_plays_no_confirmation);
    RUN_TEST(test_speak_mode_tool_off_stops_playback);
    RUN_TEST(test_speak_mode_tool_on_failure);
    RUN_TEST(test_speak_mode_tool_on_silent_server);
    RUN_TEST(test_speak_mode_tool_idempotent);
    RUN_TEST(test_off_by_default);
    RUN_TEST(test_speak_on);
    RUN_TEST(test_speak_on_failure_stays_off);
    RUN_TEST(test_speaks_final_answers_only);
    RUN_TEST(test_hook_answers_before_playback);
    RUN_TEST(test_user_input_stops_playback);
    RUN_TEST(test_turn_end_interrupted_stops);
    RUN_TEST(test_speak_stop_keeps_on);
    RUN_TEST(test_speak_toggle_and_usage);
    RUN_TEST(test_speak_on_missing_tools);
    RUN_TEST(test_speak_on_abandoned);
    RUN_TEST(test_rapid_answers_leave_one_player);
    RUN_TEST(test_hook_after_failed_answer_still_answers);
    RUN_TEST(test_stdin_eof_stops_playback);
    RUN_TEST(test_sigterm_stops_playback);
    RUN_TEST(test_answer_setup_failure_logged);
    RUN_TEST(test_sigterm_during_turn_on);
    RUN_TEST(test_unparseable_line);
    RUN_TEST(test_connect_failure_names_endpoint);
    RUN_TEST(test_failed_answer_notice_once);
    RUN_TEST(test_config_notes_notice);
    RUN_TEST(test_config_long_line_discarded);
    RUN_TEST(test_config_line_length_boundary);
    RUN_TEST(test_config_nul_byte_line);
    RUN_TEST(test_cancel_notification_idle);
    RUN_TEST(test_cancel_notification_during_turn_on);
    int result = UNITY_END();
    mock_api_server_stop(&g_server);
    return result;
}
