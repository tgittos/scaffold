/* voice-capture plugin driven over stdio, with fake parecord/pw-record scripts on PATH. */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "../mock_api_server.h"
#include <cJSON.h>
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_PATH "out/plugins/voice-capture"
#define TEST_PORT 18974
#define LISTENING_NOTICE "Listening: speak, then pause. Say or type /listen to stop."
#define STATUS_ON "\xF0\x9F\x8E\xA4 listening"
#define LINE_ON "Listen mode is on: the user is speaking, and their messages are speech transcripts that may contain recognition errors. Keep answers conversational."
#define LINE_OFF "Listen mode is off. The listen_mode tool turns it on."

/* 1 s of 0x0C0C samples (RMS ~0.09), then silence until killed. */
#define SPEECH_BODY "head -c 32000 /dev/zero | tr '\\0' '\\014'\nexec cat /dev/zero\n"
/* Exact digital zeros: a blocked microphone. */
#define ZEROS_BODY "exec cat /dev/zero\n"
/* Samples of 0x0101 (RMS ~0.008, under the default threshold): a quiet room. */
#define NOISE_BODY "exec tr '\\0' '\\001' < /dev/zero\n"
/* A recorder that delivers nothing until killed. */
#define SLEEP_BODY "exec sleep 30\n"
/* 300 ms of speech, then no more audio. */
#define SPEECH_THEN_STALL_BODY "head -c 9600 /dev/zero | tr '\\0' '\\014'\nexec sleep 30\n"
#define API_KEY "sk-test-secret-4242"

static char root[64], bin_dir[128], home_dir[128], tmp_dir[128], scaffold_home[128];

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

void setUp(void) {
    snprintf(root, sizeof(root), "/tmp/voice-plugin-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
    snprintf(bin_dir, sizeof(bin_dir), "%s/bin", root);
    snprintf(home_dir, sizeof(home_dir), "%s/home", root);
    snprintf(tmp_dir, sizeof(tmp_dir), "%s/tmp", root);
    snprintf(scaffold_home, sizeof(scaffold_home), "%s/scaffold-home", root);
    char conf_dir[192];
    snprintf(conf_dir, sizeof(conf_dir), "%s/.local/scaffold", home_dir);
    mkdir(bin_dir, 0755);
    mkdir(home_dir, 0755);
    mkdir(tmp_dir, 0755);
    mkdir(scaffold_home, 0755);
    char p[192];
    snprintf(p, sizeof(p), "%s/.local", home_dir);
    mkdir(p, 0755);
    mkdir(conf_dir, 0755);
}

static pid_t g_plugin_pid;
static int g_server_running;
static void stop_server(void);
static const char *root_file(const char *name);

/* Also runs after a failed assertion, so nothing a test started outlives it. */
void tearDown(void) {
    if (g_plugin_pid > 0) {
        kill(g_plugin_pid, SIGKILL);
        waitpid(g_plugin_pid, NULL, 0);
        g_plugin_pid = 0;
    }
    const char *names[] = { "parecord.pid", "pw-record.pid", "parecord.ppid" };
    for (int i = 0; i < 3; i++) {
        int pid = atoi(root_file(names[i]));
        if (pid > 0) kill(pid, SIGKILL);
    }
    if (g_server_running) stop_server();
    nftw(root, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
}

/* Writes an executable bash script bin_dir/name that logs its ignored-signal
 * mask, parent pid, args and pid (last, so a pid means the rest are written), then runs body. */
static void fake_recorder(const char *name, const char *body) {
    char path[192];
    snprintf(path, sizeof(path), "%s/%s", bin_dir, name);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, "#!/bin/bash\nexport PATH=/usr/bin:/bin\n"
               "grep SigIgn /proc/$$/status | cut -f2 > %s/%s.sigign\n"
               "echo $PPID > %s/%s.ppid\necho >> %s/%s.starts\necho \"$*\" > %s/%s.args\necho $$ > %s/%s.pid\n%s",
            root, name, root, name, root, name, root, name, root, name, body);
    fclose(f);
    chmod(path, 0755);
}

static void write_config(const char *contents) {
    char path[256];
    snprintf(path, sizeof(path), "%s/.local/scaffold/voice.conf", home_dir);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(contents, f);
    fclose(f);
}

/* Contents of root/name with the trailing newline removed, or "" when absent. */
static const char *root_file(const char *name) {
    static char buf[512];
    char path[192];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return buf;
    if (!fgets(buf, sizeof(buf), f)) buf[0] = '\0';
    fclose(f);
    buf[strcspn(buf, "\n")] = '\0';
    return buf;
}

static int wait_for_root_file(const char *name, int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        if (root_file(name)[0]) return 1;
        usleep(10000);
    }
    return 0;
}

static int count_voice_files(void) {
    DIR *d = opendir(tmp_dir);
    TEST_ASSERT_NOT_NULL(d);
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (strncmp(e->d_name, "scaffold-voice-", 15) == 0) n++;
    closedir(d);
    return n;
}

/* A process is gone once /proc has no entry for it or it is a zombie awaiting its new parent. */
static int process_gone(pid_t pid, int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    for (;;) {
        FILE *f = fopen(path, "r");
        if (!f) return 1;
        char buf[512] = "";
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = '\0';
        char *paren = strrchr(buf, ')');
        if (paren && paren[1] == ' ' && paren[2] == 'Z') return 1;
        if (now_ms() >= deadline) return 0;
        usleep(10000);
    }
}


static int count_lines(const char *name) {
    char path[192], line[512];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int n = 0;
    while (fgets(line, sizeof(line), f)) n++;
    fclose(f);
    return n;
}

static int wait_for_starts(const char *recorder, int n, int timeout_ms) {
    char name[64];
    snprintf(name, sizeof(name), "%s.starts", recorder);
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        if (count_lines(name) >= n) return 1;
        usleep(10000);
    }
    return 0;
}

/* --- Plugin process --- */

#define QUEUE_MAX 512

typedef struct {
    pid_t pid;
    int in_fd, out_fd;
    char *queue[QUEUE_MAX]; /* lines read while waiting for another one */
    int queued;
    int submits_left_over;  /* input/submit lines never consumed, counted by plugin_stop */
} Plugin;

static char g_line[1024 * 1024];

static int read_line(int fd, char *buf, size_t size, int timeout_ms) {
    size_t used = 0;
    long deadline = now_ms() + timeout_ms;
    while (used + 1 < size) {
        long left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, (int)left) <= 0) return -1;
        ssize_t n = read(fd, buf + used, 1);
        if (n <= 0) return -1;
        if (buf[used] == '\n') {
            buf[used] = '\0';
            return (int)used;
        }
        used++;
    }
    return -1;
}

static void plugin_start(Plugin *p) {
    memset(p, 0, sizeof(*p));
    int in_pipe[2], out_pipe[2];
    TEST_ASSERT_EQUAL(0, pipe(in_pipe));
    TEST_ASSERT_EQUAL(0, pipe(out_pipe));
    pid_t pid = fork();
    TEST_ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        char err_path[192];
        snprintf(err_path, sizeof(err_path), "%s/plugin.stderr", root);
        int err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (err_fd >= 0) dup2(err_fd, STDERR_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        setenv("PATH", bin_dir, 1);
        setenv("HOME", home_dir, 1);
        setenv("TMPDIR", tmp_dir, 1);
        setenv("SCAFFOLD_HOME", scaffold_home, 1);
        execl(PLUGIN_PATH, PLUGIN_PATH, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    p->pid = pid;
    g_plugin_pid = pid;
    p->in_fd = in_pipe[1];
    p->out_fd = out_pipe[0];
}

static void plugin_send(Plugin *p, const char *method, const char *params, int id) {
    char req[1024];
    int n = snprintf(req, sizeof(req), "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s,\"id\":%d}\n",
                     method, params, id);
    TEST_ASSERT_EQUAL(n, write(p->in_fd, req, (size_t)n));
}

static void send_raw(Plugin *p, const char *line) {
    TEST_ASSERT_EQUAL((long)strlen(line), write(p->in_fd, line, strlen(line)));
}

#define INTERRUPT_LINE "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/interrupt\"}\n"
#define CANCEL_LINE "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":2,\"reason\":\"cancelled\"}}\n"

static int msg_matches(const cJSON *m, const char *method, int id) {
    if (method) {
        const char *got = cJSON_GetStringValue(cJSON_GetObjectItem(m, "method"));
        return got && strcmp(got, method) == 0;
    }
    const cJSON *i = cJSON_GetObjectItem(m, "id");
    return cJSON_IsNumber(i) && i->valueint == id;
}

/* The oldest line that is notification `method` (when given) or the reply to
 * `id`; earlier lines are kept for later takes. Caller deletes the result. */
static cJSON *take(Plugin *p, const char *method, int id, int max_ms) {
    for (int i = 0; i < p->queued; i++) {
        cJSON *m = cJSON_Parse(p->queue[i]);
        TEST_ASSERT_NOT_NULL(m);
        if (msg_matches(m, method, id)) {
            free(p->queue[i]);
            memmove(&p->queue[i], &p->queue[i + 1], (size_t)(p->queued - i - 1) * sizeof(char *));
            p->queued--;
            return m;
        }
        cJSON_Delete(m);
    }
    long deadline = now_ms() + max_ms;
    for (;;) {
        long left = deadline - now_ms();
        TEST_ASSERT_TRUE_MESSAGE(left > 0 && read_line(p->out_fd, g_line, sizeof(g_line), (int)left) >= 0,
                                 method ? method : "plugin did not reply in time");
        cJSON *m = cJSON_Parse(g_line);
        TEST_ASSERT_NOT_NULL_MESSAGE(m, "plugin wrote a line that is not JSON");
        if (msg_matches(m, method, id)) return m;
        TEST_ASSERT_TRUE(p->queued < QUEUE_MAX);
        p->queue[p->queued++] = strdup(g_line);
        cJSON_Delete(m);
    }
}

static cJSON *plugin_result(Plugin *p, int id, int max_ms, cJSON **reply) {
    *reply = take(p, NULL, id, max_ms);
    cJSON *result = cJSON_GetObjectItem(*reply, "result");
    TEST_ASSERT_NOT_NULL(result);
    return result;
}

static const char *param_text(const cJSON *m) {
    return cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(m, "params"), "text"));
}

static void expect_note(Plugin *p, const char *method, const char *want, int max_ms) {
    cJSON *m = take(p, method, 0, max_ms);
    const char *got = param_text(m);
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_EQUAL_STRING(want, got);
    cJSON_Delete(m);
}

static void expect_status(Plugin *p, const char *want) { expect_note(p, "status/set", want, 5000); }
static void expect_notice(Plugin *p, const char *want, int max_ms) { expect_note(p, "notice", want, max_ms); }
static void expect_submit(Plugin *p, const char *want, int max_ms) { expect_note(p, "input/submit", want, max_ms); }

static int queued_with(Plugin *p, const char *method) {
    int n = 0;
    for (int i = 0; i < p->queued; i++) {
        cJSON *m = cJSON_Parse(p->queue[i]);
        if (m && msg_matches(m, method, 0)) n++;
        cJSON_Delete(m);
    }
    return n;
}

static void plugin_init_with(Plugin *p, const char *params) {
    plugin_start(p);
    plugin_send(p, "initialize", params, 1);
    cJSON *reply;
    plugin_result(p, 1, 2000, &reply);
    cJSON_Delete(reply);
}

static void plugin_init(Plugin *p) { plugin_init_with(p, "{\"protocol_version\":2,\"mode\":\"repl\"}"); }

static void plugin_stop(Plugin *p) {
    plugin_send(p, "shutdown", "{}", 99);
    cJSON *reply;
    plugin_result(p, 99, 5000, &reply);
    cJSON_Delete(reply);
    close(p->in_fd);
    close(p->out_fd);
    long deadline = now_ms() + 2000;
    int status;
    while (waitpid(p->pid, &status, WNOHANG) == 0) {
        if (now_ms() >= deadline) TEST_FAIL_MESSAGE("plugin did not exit after shutdown");
        usleep(10000);
    }
    g_plugin_pid = 0;
    p->submits_left_over = queued_with(p, "input/submit");
    for (int i = 0; i < p->queued; i++) free(p->queue[i]);
    p->queued = 0;
}

/* Closes the plugin's stdin and waits for it to exit. */
static void plugin_hang_up_and_wait(Plugin *p) {
    close(p->in_fd);
    p->in_fd = -1;
    long deadline = now_ms() + 15000;
    int status;
    while (waitpid(p->pid, &status, WNOHANG) == 0) {
        if (now_ms() >= deadline) TEST_FAIL_MESSAGE("plugin did not exit after stdin hung up");
        usleep(10000);
    }
    g_plugin_pid = 0;
    close(p->out_fd);
}

static int g_id = 1;

static cJSON *toggle_command(Plugin *p, cJSON **reply) {
    plugin_send(p, "command/execute", "{\"name\":\"listen\",\"args\":\"\"}", ++g_id);
    return plugin_result(p, g_id, 5000, reply);
}

/* /listen turning listening on: its notice, then the footer segment. */
static void listen_on(Plugin *p) {
    cJSON *reply;
    cJSON *r = toggle_command(p, &reply);
    TEST_ASSERT_EQUAL_STRING(LISTENING_NOTICE, cJSON_GetStringValue(cJSON_GetObjectItem(r, "notice")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(r, "error"));
    cJSON_Delete(reply);
    expect_status(p, STATUS_ON);
}

static cJSON *call_tool(Plugin *p, const char *arguments, cJSON **reply) {
    char params[128];
    snprintf(params, sizeof(params), "{\"name\":\"listen_mode\",\"arguments\":%s}", arguments);
    plugin_send(p, "tool/execute", params, ++g_id);
    return plugin_result(p, g_id, 5000, reply);
}

/* The line context_enhance appends to `base`. */
static void expect_hook_line(Plugin *p, const char *base, const char *want) {
    char params[128];
    snprintf(params, sizeof(params), "{\"user_message\":\"hi\",\"dynamic_context\":\"%s\"}", base);
    plugin_send(p, "hook/context_enhance", params, ++g_id);
    cJSON *reply;
    cJSON *r = plugin_result(p, g_id, 2000, &reply);
    const char *got = cJSON_GetStringValue(cJSON_GetObjectItem(r, "dynamic_context"));
    TEST_ASSERT_NOT_NULL(got);
    char expect[512];
    snprintf(expect, sizeof(expect), "%s%s%s", base, base[0] ? "\n" : "", want);
    TEST_ASSERT_EQUAL_STRING(expect, got);
    TEST_ASSERT_EQUAL_STRING("continue", cJSON_GetStringValue(cJSON_GetObjectItem(r, "action")));
    cJSON_Delete(reply);
}

static void expect_listening(Plugin *p, int on) { expect_hook_line(p, "", on ? LINE_ON : LINE_OFF); }

/* Listening is off, no clip files remain and no notice or submit was queued. */
static void expect_quiet_stop(Plugin *p) {
    plugin_stop(p);
    TEST_ASSERT_EQUAL_INT(0, p->submits_left_over);
    TEST_ASSERT_EQUAL_INT(0, count_voice_files());
}

/* --- Mock transcription server --- */

static MockAPIServer g_server;
static MockAPIResponse g_resp;
static char g_request[8192];
static int g_requests;

static char *capture_request(const char *body, void *ud) {
    (void)ud;
    g_requests++;
    snprintf(g_request, sizeof(g_request), "%s", body ? body : "");
    return strdup("{\"text\":\"  hello there  \"}");
}

static void start_server(MockAPIResponse r) {
    g_resp = r;
    g_resp.endpoint = "/v1/audio/transcriptions";
    g_resp.method = "POST";
    g_requests = 0;
    g_server = (MockAPIServer){ .port = TEST_PORT, .responses = &g_resp, .response_count = 1 };
    mock_api_server_start(&g_server);
    g_server_running = 1;
    mock_api_server_wait_ready(&g_server, 2000);
}

static void stop_server(void) {
    mock_api_server_stop(&g_server);
    g_server_running = 0;
}

/* Points voice.conf at the mock server, followed by extra lines. */
static void config_for_server_with(const char *extra) {
    char conf[512];
    snprintf(conf, sizeof(conf),
             "endpoint=http://127.0.0.1:%d/v1/audio/transcriptions\nmodel=test-stt-model\n%s", TEST_PORT, extra);
    write_config(conf);
}

static void config_for_server(void) { config_for_server_with(""); }

/* Listens until the plugin submits `want`, then stops. */
static void expect_utterance(const char *want, int max_ms) {
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    expect_submit(&p, want, max_ms);
    plugin_stop(&p);
    TEST_ASSERT_EQUAL_INT(0, count_voice_files());
}

/* Listens until the plugin reports `notice` and switches listening off. */
static void expect_failure(const char *notice, int max_ms) {
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    expect_notice(&p, notice, max_ms);
    expect_status(&p, "");
    expect_listening(&p, 0);
    expect_quiet_stop(&p);
}

/* --- Tests --- */

static void test_manifest(void) {
    Plugin p;
    plugin_start(&p);
    plugin_send(&p, "initialize", "{\"protocol_version\":2}", 1);
    cJSON *reply;
    cJSON *r = plugin_result(&p, 1, 2000, &reply);
    TEST_ASSERT_EQUAL_STRING("voice-capture", cJSON_GetObjectItem(r, "name")->valuestring);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetObjectItem(r, "protocol_version")->valueint);
    char *hooks = cJSON_PrintUnformatted(cJSON_GetObjectItem(r, "hooks"));
    TEST_ASSERT_EQUAL_STRING("[\"context_enhance\"]", hooks);
    free(hooks);
    char *tools = cJSON_PrintUnformatted(cJSON_GetObjectItem(r, "tools"));
    TEST_ASSERT_EQUAL_STRING("[{\"name\":\"listen_mode\",\"description\":\"Turn hands-free listening on or off. "
                             "When on, the user talks instead of typing; each pause sends what they said.\","
                             "\"parameters\":[{\"name\":\"on\",\"type\":\"boolean\","
                             "\"description\":\"true to listen, false to stop\",\"required\":true}]}]", tools);
    free(tools);
    char *cmds = cJSON_PrintUnformatted(cJSON_GetObjectItem(r, "commands"));
    TEST_ASSERT_EQUAL_STRING("[{\"name\":\"listen\",\"description\":\"Toggle hands-free voice conversation\"}]", cmds);
    free(cmds);
    cJSON_Delete(reply);
    plugin_stop(&p);
}

static void test_refuses_older_protocol(void) {
    const char *old_hosts[] = {"{\"protocol_version\":1,\"mode\":\"repl\"}", "{\"mode\":\"repl\"}"};
    for (int i = 0; i < 2; i++) {
        Plugin p;
        plugin_start(&p);
        plugin_send(&p, "initialize", old_hosts[i], 1);
        cJSON *reply = take(&p, NULL, 1, 2000);
        TEST_ASSERT_NULL(cJSON_GetObjectItem(reply, "result"));
        TEST_ASSERT_EQUAL_STRING("needs a newer scaffold (plugin protocol 2); run scaffold --update",
                                 cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(reply, "error"), "message")));
        cJSON_Delete(reply);
        plugin_stop(&p);
    }
}

static void test_command_toggles_listening(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    expect_listening(&p, 0);
    listen_on(&p);
    expect_listening(&p, 1);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    cJSON *reply;
    cJSON *r = toggle_command(&p, &reply);
    TEST_ASSERT_EQUAL_STRING("Listening off.", cJSON_GetStringValue(cJSON_GetObjectItem(r, "notice")));
    cJSON_Delete(reply);
    expect_status(&p, "");
    expect_listening(&p, 0);
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 2000));
    expect_quiet_stop(&p);
}

static void test_tool_toggles_listening(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    cJSON *reply;
    cJSON *r = call_tool(&p, "{\"on\":true}", &reply);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("{\"listen_mode\":\"on\"}", cJSON_GetStringValue(cJSON_GetObjectItem(r, "result")));
    cJSON_Delete(reply);
    expect_status(&p, STATUS_ON);
    expect_listening(&p, 1);
    r = call_tool(&p, "{\"on\":true}", &reply); /* already on: no second footer update */
    TEST_ASSERT_EQUAL_STRING("{\"listen_mode\":\"on\"}", cJSON_GetStringValue(cJSON_GetObjectItem(r, "result")));
    cJSON_Delete(reply);
    r = call_tool(&p, "{\"on\":false}", &reply);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("{\"listen_mode\":\"off\"}", cJSON_GetStringValue(cJSON_GetObjectItem(r, "result")));
    cJSON_Delete(reply);
    expect_status(&p, "");
    expect_listening(&p, 0);
    r = call_tool(&p, "{\"on\":\"yes\"}", &reply);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    cJSON_Delete(reply);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "status/set"));
    expect_quiet_stop(&p);
}

static void test_missing_recorder_fails_both_entry_points(void) {
    Plugin p;
    plugin_init(&p);
    cJSON *reply;
    cJSON *r = toggle_command(&p, &reply);
    TEST_ASSERT_EQUAL_STRING("voice capture needs parecord (pulseaudio-utils) or pw-record (pipewire-bin)",
                             cJSON_GetStringValue(cJSON_GetObjectItem(r, "error")));
    cJSON_Delete(reply);
    r = call_tool(&p, "{\"on\":true}", &reply);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(r, "success")));
    TEST_ASSERT_EQUAL_STRING("voice capture needs parecord (pulseaudio-utils) or pw-record (pipewire-bin)",
                             cJSON_GetStringValue(cJSON_GetObjectItem(r, "result")));
    cJSON_Delete(reply);
    expect_listening(&p, 0);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "status/set"));
    expect_quiet_stop(&p);
}

static void test_context_enhance_appends_one_line(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    expect_hook_line(&p, "base", LINE_OFF);
    listen_on(&p);
    expect_hook_line(&p, "base", LINE_ON);
    expect_hook_line(&p, "", LINE_ON);
    expect_quiet_stop(&p);
}

static void test_utterance_is_submitted(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    expect_utterance("hello there", 10000);
    stop_server();
    TEST_ASSERT_EQUAL_STRING("--raw --format=s16le --rate=16000 --channels=1", root_file("parecord.args"));
    /* The model comes from $HOME/.local/scaffold/voice.conf although SCAFFOLD_HOME is set. */
    TEST_ASSERT_NOT_NULL(strstr(g_request, "test-stt-model"));
    TEST_ASSERT_NOT_NULL(strstr(g_request, "filename=\"audio.wav\""));
}

static void test_listening_continues_after_each_utterance(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    expect_submit(&p, "hello there", 10000);
    expect_submit(&p, "hello there", 10000);
    plugin_stop(&p);
    stop_server();
    TEST_ASSERT_TRUE(g_requests >= 2);
}

static void test_parecord_preferred_over_pw_record(void) {
    fake_recorder("parecord", SLEEP_BODY);
    fake_recorder("pw-record", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    expect_quiet_stop(&p);
    TEST_ASSERT_EQUAL_STRING("", root_file("pw-record.args"));
}

static void test_pw_record_fallback(void) {
    fake_recorder("pw-record", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("pw-record.args", 2000));
    expect_quiet_stop(&p);
    TEST_ASSERT_EQUAL_STRING("--format=s16 --rate=16000 --channels=1 -", root_file("pw-record.args"));
}

static void test_silence_submits_nothing(void) {
    fake_recorder("parecord", NOISE_BODY);
    write_config("no_speech_ms=1000\n");
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_starts("parecord", 3, 10000));
    expect_listening(&p, 1);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "notice"));
    expect_quiet_stop(&p);
}

static void test_blank_transcript_submits_nothing(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 200, .response_body = "{\"text\":\"  \\n \"}" });
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_starts("parecord", 2, 10000));
    expect_listening(&p, 1);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "notice"));
    expect_quiet_stop(&p);
    stop_server();
}

static void test_interrupt_while_recording_stops_without_upload(void) {
    fake_recorder("parecord", SLEEP_BODY);
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    config_for_server();
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    send_raw(&p, INTERRUPT_LINE);
    expect_status(&p, "");
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 2000));
    expect_listening(&p, 0);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "notice"));
    expect_quiet_stop(&p);
    TEST_ASSERT_EQUAL_INT(0, g_requests);
    stop_server();
}

static int g_abandon_fd = -1;
static long g_abandon_at;
static const char *g_abandon_line;

/* Runs on the server thread once the request has arrived: sends the line,
 * then holds the response back so it lands mid-transfer. */
static char *line_then_stall(const char *body, void *ud) {
    (void)body; (void)ud;
    g_requests++;
    g_abandon_at = now_ms();
    (void)!write(g_abandon_fd, g_abandon_line, strlen(g_abandon_line));
    usleep(2000 * 1000);
    return strdup("{\"text\":\"late\"}");
}

static void test_interrupt_while_transcribing_drops_the_clip(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    g_abandon_at = 0;
    g_abandon_line = INTERRUPT_LINE;
    start_server((MockAPIResponse){ .response_code = 200, .callback = line_then_stall });
    Plugin p;
    plugin_init(&p);
    g_abandon_fd = p.in_fd;
    listen_on(&p);
    expect_status(&p, "");
    TEST_ASSERT_TRUE_MESSAGE(g_abandon_at > 0, "listening stopped before the request reached the server");
    expect_listening(&p, 0);
    TEST_ASSERT_EQUAL_INT(0, count_voice_files());
    expect_quiet_stop(&p);
    stop_server();
}

static void test_dead_mic_notifies_and_stops(void) {
    fake_recorder("parecord", ZEROS_BODY);
    expect_failure("The microphone is sending no audio. Check that a microphone is connected and not muted.", 10000);
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 1000));
}

static void test_recorder_exit_notifies_and_stops(void) {
    fake_recorder("parecord", "exit 1\n");
    expect_failure("transcription failed: parecord stopped recording", 5000);
}

static void test_http_error_notifies_and_stops(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 500, .response_body = "boom" });
    expect_failure("transcription failed: HTTP 500: boom", 10000);
    stop_server();
}

static void test_transport_error_is_verbatim(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    char want[256];
    snprintf(want, sizeof(want), "transcription failed: %s", curl_easy_strerror(CURLE_COULDNT_CONNECT));
    expect_failure(want, 10000);
}

static void test_recorder_starts_with_default_sigpipe(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    expect_quiet_stop(&p);
    const char *mask = root_file("parecord.sigign");
    TEST_ASSERT_TRUE_MESSAGE(mask[0], "recorder did not log its signal mask");
    unsigned long long ignored = strtoull(mask, NULL, 16);
    TEST_ASSERT_EQUAL_INT(0, (int)((ignored >> (SIGPIPE - 1)) & 1));
}

static void test_killed_recording_child_takes_recorder_down(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    kill(atoi(root_file("parecord.ppid")), SIGKILL);
    expect_notice(&p, "transcription failed: recording stopped by signal 9", 5000);
    expect_status(&p, "");
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 1000));
    expect_quiet_stop(&p);
}

static void test_killed_plugin_stops_recording(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    kill(p.pid, SIGKILL);
    waitpid(p.pid, NULL, 0);
    g_plugin_pid = 0;
    close(p.in_fd);
    close(p.out_fd);
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 1500));
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.ppid")), 1500));
}

static void test_deadline_after_speech_submits(void) {
    fake_recorder("parecord", SPEECH_THEN_STALL_BODY);
    config_for_server_with("max_duration_ms=1000\n");
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    expect_utterance("hello there", 10000);
    stop_server();
}

static void test_wall_clock_deadline_is_silent(void) {
    fake_recorder("parecord", SLEEP_BODY);
    write_config("max_duration_ms=500\n");
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    long t0 = now_ms();
    TEST_ASSERT_TRUE(wait_for_starts("parecord", 2, 25000)); /* the recorder would run 30 s */
    TEST_ASSERT_GREATER_OR_EQUAL(2400, now_ms() - t0);
    expect_listening(&p, 1);
    expect_quiet_stop(&p);
}

static void test_silent_device_stops_at_no_speech_ms(void) {
    fake_recorder("parecord", SLEEP_BODY);
    write_config("no_speech_ms=1000\n");
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    long t0 = now_ms();
    TEST_ASSERT_TRUE(wait_for_starts("parecord", 2, 25000));
    TEST_ASSERT_GREATER_OR_EQUAL(900, now_ms() - t0);
    expect_quiet_stop(&p);
}

static void test_gate_not_below_no_speech_falls_back_to_defaults(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server_with("no_speech_ms=100\n");
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    expect_utterance("hello there", 10000);
    stop_server();
}

static int log_line_count(const char *needle) {
    char path[256], line[512];
    snprintf(path, sizeof(path), "%s/.local/scaffold/logs/voice-capture.log", home_dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int n = 0;
    while (fgets(line, sizeof(line), f))
        if (strstr(line, needle)) n++;
    fclose(f);
    return n;
}

static void test_rejected_config_value_is_logged(void) {
    fake_recorder("parecord", SLEEP_BODY);
    write_config("silence_ms=abc\nspeech_gate_ms=40000\n");
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    expect_quiet_stop(&p);
    char path[256];
    snprintf(path, sizeof(path), "%s/.local/scaffold/logs/voice-capture.log", home_dir);
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    char log[1024] = "";
    size_t n = fread(log, 1, sizeof(log) - 1, f);
    log[n] = '\0';
    fclose(f);
    TEST_ASSERT_NOT_NULL(strstr(log, "silence_ms=abc"));
    TEST_ASSERT_NOT_NULL(strstr(log, "using silence_ms=600"));
    TEST_ASSERT_NOT_NULL(strstr(log, "using speech_gate_ms=150"));
}

static void test_config_notice_shown_when_notes_change(void) {
    fake_recorder("parecord", NOISE_BODY);
    write_config("silence_ms=abc\nbogus=1\nwhat\nno_speech_ms=1000\n");
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    expect_notice(&p, "voice.conf: silence_ms=abc is not a whole number from 1 to 2147483647, using silence_ms=600; "
                      "unknown key bogus; line 3 not understood", 5000);
    TEST_ASSERT_TRUE(wait_for_starts("parecord", 3, 10000)); /* one report per listen start, not per clip */
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "notice"));
    cJSON *reply;
    toggle_command(&p, &reply); /* off */
    cJSON_Delete(reply);
    write_config("other=1\nno_speech_ms=1000\n");
    toggle_command(&p, &reply);
    cJSON_Delete(reply);
    expect_notice(&p, "voice.conf: unknown key other", 10000);
    expect_quiet_stop(&p);
    TEST_ASSERT_EQUAL_INT(1, log_line_count("unknown key bogus"));
    TEST_ASSERT_EQUAL_INT(1, log_line_count("unknown key other"));
}

static void test_listen_config_starts_listening(void) {
    fake_recorder("parecord", SLEEP_BODY);
    write_config("listen=on\n");
    Plugin p;
    plugin_init(&p);
    expect_status(&p, STATUS_ON);
    expect_listening(&p, 1);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 2000));
    expect_quiet_stop(&p);
}

static void test_listen_config_ignored_outside_the_repl(void) {
    fake_recorder("parecord", SLEEP_BODY);
    write_config("listen=on\n");
    Plugin p;
    plugin_init_with(&p, "{\"protocol_version\":2,\"mode\":\"oneshot\"}");
    expect_listening(&p, 0);
    TEST_ASSERT_EQUAL_INT(0, queued_with(&p, "status/set"));
    expect_quiet_stop(&p);
}

static void test_unrelated_notifications_are_ignored(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    send_raw(&p, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/other\",\"params\":{}}\n");
    send_raw(&p, CANCEL_LINE);
    expect_listening(&p, 1); /* the first reply is the request's, and listening goes on */
    expect_quiet_stop(&p);
}

static void test_stdin_hangup_while_recording_kills_recorder(void) {
    fake_recorder("parecord", SLEEP_BODY);
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    TEST_ASSERT_TRUE(wait_for_root_file("parecord.pid", 5000));
    plugin_hang_up_and_wait(&p);
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 5000));
    TEST_ASSERT_EQUAL_INT(0, count_voice_files());
}

static char *hang_up_then_stall(const char *body, void *ud) {
    (void)body; (void)ud;
    g_requests++;
    close(g_abandon_fd);
    usleep(2000 * 1000);
    return strdup("{\"text\":\"late\"}");
}

static void test_stdin_hangup_while_transcribing_deletes_clip(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 200, .callback = hang_up_then_stall });
    Plugin p;
    plugin_init(&p);
    g_abandon_fd = p.in_fd;
    listen_on(&p);
    p.in_fd = -1;
    plugin_hang_up_and_wait(&p);
    TEST_ASSERT_TRUE(process_gone(atoi(root_file("parecord.pid")), 5000));
    TEST_ASSERT_EQUAL_INT(0, count_voice_files());
    stop_server();
}

static void test_api_key_is_sent_and_never_shown(void) {
    fake_recorder("parecord", SPEECH_BODY);
    config_for_server_with("api_key=" API_KEY "\n");
    start_server((MockAPIResponse){ .response_code = 200, .callback = capture_request });
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    cJSON *m = take(&p, "input/submit", 0, 10000);
    char *text = cJSON_PrintUnformatted(m);
    cJSON_Delete(m);
    plugin_stop(&p);
    stop_server();
    TEST_ASSERT_NOT_NULL(strstr(mock_api_server_last_headers(), "Authorization: Bearer " API_KEY "\r\n"));
    TEST_ASSERT_NOT_NULL(strstr(text, "hello there"));
    TEST_ASSERT_NULL(strstr(text, API_KEY));
    free(text);
    char path[192];
    snprintf(path, sizeof(path), "%s/plugin.stderr", root);
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    char log[8192];
    size_t n = fread(log, 1, sizeof(log) - 1, f);
    fclose(f);
    log[n] = '\0';
    TEST_ASSERT_NULL(strstr(log, API_KEY));
}

#define BIG_TEXT_LEN 200000

static char *big_transcript(const char *body, void *ud) {
    (void)body; (void)ud;
    char *json = malloc(BIG_TEXT_LEN + 32);
    TEST_ASSERT_NOT_NULL(json);
    int n = snprintf(json, 32, "{\"text\":\"");
    memset(json + n, 'a', BIG_TEXT_LEN);
    memcpy(json + n + BIG_TEXT_LEN, "\"}", 3);
    return json;
}

/* A submit far larger than a pipe buffer is written while replies are written. */
static void test_lines_never_interleave_under_a_concurrent_request(void) {
    fake_recorder("parecord", "sleep 0.2\n" SPEECH_BODY);
    config_for_server();
    start_server((MockAPIResponse){ .response_code = 200, .callback = big_transcript });
    Plugin p;
    plugin_init(&p);
    listen_on(&p);
    long deadline = now_ms() + 15000;
    int replies = 0;
    while (queued_with(&p, "input/submit") == 0 && now_ms() < deadline) {
        char params[64];
        snprintf(params, sizeof(params), "{\"dynamic_context\":\"\"}");
        plugin_send(&p, "hook/context_enhance", params, ++g_id);
        cJSON *reply;
        plugin_result(&p, g_id, 5000, &reply); /* fails when any line is not whole JSON */
        cJSON_Delete(reply);
        replies++;
        if (replies % 8 == 0) usleep(1000);
    }
    cJSON *m = take(&p, "input/submit", 0, 15000);
    TEST_ASSERT_EQUAL_INT(BIG_TEXT_LEN, (int)strlen(param_text(m)));
    cJSON_Delete(m);
    plugin_stop(&p);
    stop_server();
}

static void touch(const char *name) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", tmp_dir, name);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
}

static int tmp_has(const char *name) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", tmp_dir, name);
    return access(path, F_OK) == 0;
}

static void test_startup_sweeps_files_of_dead_pids(void) {
    pid_t dead = fork();
    if (dead == 0) _exit(0);
    waitpid(dead, NULL, 0);
    char dead_wav[64], dead_err[64], live_wav[64];
    snprintf(dead_wav, sizeof(dead_wav), "scaffold-voice-%d.wav", (int)dead);
    snprintf(dead_err, sizeof(dead_err), "scaffold-voice-%d.err", (int)dead);
    snprintf(live_wav, sizeof(live_wav), "scaffold-voice-%d.wav", (int)getpid());
    touch(dead_wav);
    touch(dead_err);
    touch(live_wav);
    touch("scaffold-voice-notes.txt");
    Plugin p;
    plugin_init(&p);
    TEST_ASSERT_FALSE(tmp_has(dead_wav));
    TEST_ASSERT_FALSE(tmp_has(dead_err));
    TEST_ASSERT_TRUE(tmp_has(live_wav));
    TEST_ASSERT_TRUE(tmp_has("scaffold-voice-notes.txt"));
    plugin_stop(&p);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    UNITY_BEGIN();
    RUN_TEST(test_manifest);
    RUN_TEST(test_refuses_older_protocol);
    RUN_TEST(test_command_toggles_listening);
    RUN_TEST(test_tool_toggles_listening);
    RUN_TEST(test_missing_recorder_fails_both_entry_points);
    RUN_TEST(test_context_enhance_appends_one_line);
    RUN_TEST(test_utterance_is_submitted);
    RUN_TEST(test_listening_continues_after_each_utterance);
    RUN_TEST(test_parecord_preferred_over_pw_record);
    RUN_TEST(test_pw_record_fallback);
    RUN_TEST(test_silence_submits_nothing);
    RUN_TEST(test_blank_transcript_submits_nothing);
    RUN_TEST(test_interrupt_while_recording_stops_without_upload);
    RUN_TEST(test_interrupt_while_transcribing_drops_the_clip);
    RUN_TEST(test_dead_mic_notifies_and_stops);
    RUN_TEST(test_recorder_exit_notifies_and_stops);
    RUN_TEST(test_http_error_notifies_and_stops);
    RUN_TEST(test_transport_error_is_verbatim);
    RUN_TEST(test_recorder_starts_with_default_sigpipe);
    RUN_TEST(test_killed_recording_child_takes_recorder_down);
    RUN_TEST(test_killed_plugin_stops_recording);
    RUN_TEST(test_deadline_after_speech_submits);
    RUN_TEST(test_wall_clock_deadline_is_silent);
    RUN_TEST(test_silent_device_stops_at_no_speech_ms);
    RUN_TEST(test_gate_not_below_no_speech_falls_back_to_defaults);
    RUN_TEST(test_rejected_config_value_is_logged);
    RUN_TEST(test_config_notice_shown_when_notes_change);
    RUN_TEST(test_listen_config_starts_listening);
    RUN_TEST(test_listen_config_ignored_outside_the_repl);
    RUN_TEST(test_unrelated_notifications_are_ignored);
    RUN_TEST(test_stdin_hangup_while_recording_kills_recorder);
    RUN_TEST(test_stdin_hangup_while_transcribing_deletes_clip);
    RUN_TEST(test_api_key_is_sent_and_never_shown);
    RUN_TEST(test_lines_never_interleave_under_a_concurrent_request);
    RUN_TEST(test_startup_sweeps_files_of_dead_pids);
    return UNITY_END();
}
