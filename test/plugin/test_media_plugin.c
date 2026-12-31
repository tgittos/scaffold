/*
 * The media plugin driven over stdio against the compiled `fake_tg` fixture.
 *
 * fake_tg models `tg serve` (protocol 1.3, PNG frames): it reads its
 * controlling tty for the pty winsize, computes hello, logs every op it
 * receives and answers open/resize/close/theme. The plugin is started with a
 * temp PATH holding the fake as `tg` (or an empty dir for the missing case),
 * a temp SCAFFOLD_HOME and soft rlimits a child would see, so the test can
 * assert the plugin raised its own limits before spawning tg.
 */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "plugins/media/tg_probe.h"
#include <cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_PATH "out/plugins/media"
#define FIXTURE_PATH "test/plugin/fixtures/media/fake_tg"

/* The standard padded base64 of fake_tg's 1x1 RGBA PNG (a multiple of 4 chars,
 * ending "==": the padding rule is part of the PNG transport). */
#define FAKE_PNG_B64 \
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mMwTpv5HwAENAIyhHMY8AAAAABJRU5ErkJggg=="

#define MEDIA_NOTIFY_PREFIX "{\"jsonrpc\":\"2.0\",\"method\":\"media/"

static char g_root[128];
static char g_bin[PATH_MAX];
static char g_empty[PATH_MAX];
static char g_home[PATH_MAX];
static char g_scaffold_home[PATH_MAX];
static char g_args_file[PATH_MAX + 64];
static char g_tg_log[PATH_MAX + 64];
static char g_pid_file[PATH_MAX + 64];
static char g_direct_log[PATH_MAX + 64];
static char g_tg_serve_log[PATH_MAX + 64];
static pid_t g_plugin_pid;
static pid_t g_fake_pid;

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st;
    (void)flag;
    (void)ftw;
    remove(path);
    return 0;
}

static char *read_whole(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (len + 1 >= cap) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = grown;
        }
        const size_t n = fread(buf + len, 1, cap - len - 1, f);
        len += n;
        if (n == 0) break;
    }
    buf[len] = '\0';
    fclose(f);
    return buf;
}

static int file_has_within(const char *path, const char *needle, int ms) {
    const long end = now_ms() + ms;
    do {
        char *text = read_whole(path);
        const int found = text != NULL && strstr(text, needle) != NULL;
        free(text);
        if (found) return 1;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

/* Reads `path` until it parses as JSON (the writer truncates then fills it). */
static cJSON *wait_json_file(const char *path, int ms) {
    const long end = now_ms() + ms;
    for (;;) {
        char *text = read_whole(path);
        cJSON *j = text != NULL ? cJSON_Parse(text) : NULL;
        free(text);
        if (j != NULL) return j;
        if (now_ms() >= end) return NULL;
        usleep(10000);
    }
}

static pid_t wait_pid_file(const char *path, int ms) {
    const long end = now_ms() + ms;
    for (;;) {
        char *text = read_whole(path);
        const pid_t pid = text != NULL ? (pid_t)atoi(text) : 0;
        free(text);
        if (pid > 0) return pid;
        if (now_ms() >= end) return 0;
        usleep(10000);
    }
}

static int pid_gone(pid_t pid, int ms) {
    const long end = now_ms() + ms;
    do {
        if (kill(pid, 0) != 0 && errno == ESRCH) return 1;
        usleep(10000);
    } while (now_ms() < end);
    return 0;
}

static void copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(in, "missing fixture (build the fake_tg target first)");
    FILE *out = fopen(dst, "wb");
    TEST_ASSERT_NOT_NULL(out);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        TEST_ASSERT_EQUAL_size_t(n, fwrite(buf, 1, n, out));
    }
    fclose(in);
    fclose(out);
    TEST_ASSERT_EQUAL_INT(0, chmod(dst, 0755));
}

void setUp(void) {
    snprintf(g_root, sizeof(g_root), "/tmp/media_plugin_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_root));
    snprintf(g_bin, sizeof(g_bin), "%s/bin", g_root);
    snprintf(g_empty, sizeof(g_empty), "%s/empty", g_root);
    snprintf(g_home, sizeof(g_home), "%s/home", g_root);
    snprintf(g_scaffold_home, sizeof(g_scaffold_home), "%s/scaffold-home", g_root);
    snprintf(g_args_file, sizeof(g_args_file), "%s/fake-args.json", g_root);
    snprintf(g_tg_log, sizeof(g_tg_log), "%s/fake-tg.log", g_root);
    snprintf(g_pid_file, sizeof(g_pid_file), "%s/fake-tg.pid", g_root);
    snprintf(g_direct_log, sizeof(g_direct_log), "%s/direct.log", g_root);
    snprintf(g_tg_serve_log, sizeof(g_tg_serve_log), "%s/logs/tg-serve.log", g_scaffold_home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(g_bin, 0755));
    TEST_ASSERT_EQUAL_INT(0, mkdir(g_empty, 0755));
    TEST_ASSERT_EQUAL_INT(0, mkdir(g_home, 0755));
    TEST_ASSERT_EQUAL_INT(0, mkdir(g_scaffold_home, 0755));
    char tg_path[PATH_MAX + 16];
    snprintf(tg_path, sizeof(tg_path), "%s/tg", g_bin);
    copy_file(FIXTURE_PATH, tg_path);
    g_plugin_pid = 0;
    g_fake_pid = 0;
}

void tearDown(void) {
    if (g_plugin_pid > 0) {
        kill(g_plugin_pid, SIGKILL);
        waitpid(g_plugin_pid, NULL, 0);
        g_plugin_pid = 0;
    }
    if (g_fake_pid > 0) {
        kill(g_fake_pid, SIGKILL);
        g_fake_pid = 0;
    }
    char *pid_text = read_whole(g_pid_file);
    if (pid_text != NULL) {
        const int pid = atoi(pid_text);
        if (pid > 0) kill((pid_t)pid, SIGKILL);
        free(pid_text);
    }
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
    nftw(g_root, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
}

/* --- Plugin process harness --- */

#define QUEUE_MAX 256
#define LINE_BUF (256 * 1024)

typedef struct {
    pid_t pid;
    int in_fd;
    int out_fd;
    int next_id;
    char *queue[QUEUE_MAX];
    int qcount;
} Plugin;

static char g_line[LINE_BUF];

static int read_line(int fd, char *buf, size_t size, int timeout_ms) {
    size_t used = 0;
    const long deadline = now_ms() + timeout_ms;
    while (used + 1 < size) {
        const long left = deadline - now_ms();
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

static void write_all(int fd, const char *text, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = write(fd, text + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        TEST_FAIL_MESSAGE("plugin stdin pipe closed");
    }
}

/* The rlimits a plugin gated by core sees before it raises its own: the
 * capped soft limits and unlimited hard limits core gives every plugin. */
static void child_lower_soft_limits(void) {
    struct rlimit lim;
    if (getrlimit(RLIMIT_CPU, &lim) == 0) {
        lim.rlim_cur = lim.rlim_max == RLIM_INFINITY || lim.rlim_max > 30 ? 30 : lim.rlim_max;
        setrlimit(RLIMIT_CPU, &lim);
    }
    if (getrlimit(RLIMIT_AS, &lim) == 0) {
        const rlim_t low = (rlim_t)512 * 1024 * 1024;
        lim.rlim_cur = lim.rlim_max != RLIM_INFINITY && lim.rlim_max < low ? lim.rlim_max : low;
        setrlimit(RLIMIT_AS, &lim);
    }
    if (getrlimit(RLIMIT_FSIZE, &lim) == 0) {
        const rlim_t low = (rlim_t)50 * 1024 * 1024;
        lim.rlim_cur = lim.rlim_max != RLIM_INFINITY && lim.rlim_max < low ? lim.rlim_max : low;
        setrlimit(RLIMIT_FSIZE, &lim);
    }
}

static void plugin_start(Plugin *p, int with_tg) {
    memset(p, 0, sizeof(*p));
    int in_pipe[2], out_pipe[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(in_pipe));
    TEST_ASSERT_EQUAL_INT(0, pipe(out_pipe));
    const pid_t pid = fork();
    TEST_ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        child_lower_soft_limits();
        setenv("PATH", with_tg ? g_bin : g_empty, 1);
        setenv("HOME", g_home, 1);
        setenv("SCAFFOLD_HOME", g_scaffold_home, 1);
        setenv("TMPDIR", g_root, 1);
        setenv("FAKE_TG_ARGS_FILE", g_args_file, 1);
        setenv("FAKE_TG_LOG", g_tg_log, 1);
        setenv("FAKE_TG_PID_FILE", g_pid_file, 1);
        execl(PLUGIN_PATH, PLUGIN_PATH, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    p->pid = pid;
    p->in_fd = in_pipe[1];
    p->out_fd = out_pipe[0];
    p->next_id = 1;
    g_plugin_pid = pid;
}

static int plugin_send_request(Plugin *p, const char *method, cJSON *params) {
    const int id = p->next_id++;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", method);
    if (params != NULL) {
        cJSON_AddItemToObject(root, "params", params);
    } else {
        cJSON_AddItemToObject(root, "params", cJSON_CreateObject());
    }
    cJSON_AddNumberToObject(root, "id", id);
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    TEST_ASSERT_NOT_NULL(text);
    char *line = malloc(strlen(text) + 2);
    TEST_ASSERT_NOT_NULL(line);
    sprintf(line, "%s\n", text);
    write_all(p->in_fd, line, strlen(line));
    free(line);
    free(text);
    return id;
}

static void plugin_notify(Plugin *p, const char *method, cJSON *params) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", method);
    if (params != NULL) {
        cJSON_AddItemToObject(root, "params", params);
    } else {
        cJSON_AddItemToObject(root, "params", cJSON_CreateObject());
    }
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    TEST_ASSERT_NOT_NULL(text);
    char *line = malloc(strlen(text) + 2);
    TEST_ASSERT_NOT_NULL(line);
    sprintf(line, "%s\n", text);
    write_all(p->in_fd, line, strlen(line));
    free(line);
    free(text);
}

static int line_matches_id(const cJSON *j, int id) {
    const cJSON *jid = cJSON_GetObjectItem(j, "id");
    return cJSON_IsNumber(jid) && (int)jid->valuedouble == id;
}

static int line_matches_method(const cJSON *j, const char *method) {
    const cJSON *m = cJSON_GetObjectItem(j, "method");
    return cJSON_IsString(m) && m->valuestring != NULL && strcmp(m->valuestring, method) == 0 &&
           cJSON_GetObjectItem(j, "id") == NULL;
}

static int line_matches(const char *line, int want_id, const char *want_method) {
    cJSON *j = cJSON_Parse(line);
    if (j == NULL) return 0;
    const int match = want_id >= 0 ? line_matches_id(j, want_id) : line_matches_method(j, want_method);
    cJSON_Delete(j);
    return match;
}

/* The next line matching `want_id` (>= 0) or notification `want_method`.
 * Non-matching lines are queued for a later wait. Caller frees. */
static char *wait_line(Plugin *p, int want_id, const char *want_method, int timeout_ms) {
    for (int i = 0; i < p->qcount; i++) {
        if (line_matches(p->queue[i], want_id, want_method)) {
            char *line = p->queue[i];
            memmove(&p->queue[i], &p->queue[i + 1], (size_t)(p->qcount - i - 1) * sizeof(char *));
            p->qcount--;
            return line;
        }
    }
    const long deadline = now_ms() + timeout_ms;
    for (;;) {
        const long left = deadline - now_ms();
        if (left <= 0) return NULL;
        if (read_line(p->out_fd, g_line, sizeof(g_line), (int)left) < 0) return NULL;
        if (line_matches(g_line, want_id, want_method)) return strdup(g_line);
        if (p->qcount >= QUEUE_MAX) {
            free(p->queue[0]);
            memmove(&p->queue[0], &p->queue[1], (size_t)(QUEUE_MAX - 1) * sizeof(char *));
            p->qcount--;
        }
        p->queue[p->qcount++] = strdup(g_line);
    }
}

static char *wait_line_id(Plugin *p, int id, int timeout_ms) {
    return wait_line(p, id, NULL, timeout_ms);
}

static char *wait_line_method(Plugin *p, const char *method, int timeout_ms) {
    return wait_line(p, -1, method, timeout_ms);
}

static void plugin_reap(Plugin *p) {
    close(p->in_fd);
    p->in_fd = -1;
    close(p->out_fd);
    p->out_fd = -1;
    const long end = now_ms() + 3000;
    int status = 0;
    while (now_ms() < end) {
        if (waitpid(p->pid, &status, WNOHANG) == p->pid) {
            g_plugin_pid = 0;
            return;
        }
        usleep(10000);
    }
    kill(p->pid, SIGKILL);
    waitpid(p->pid, &status, 0);
    g_plugin_pid = 0;
    TEST_FAIL_MESSAGE("plugin did not exit");
}

static void plugin_shutdown(Plugin *p) {
    const int id = plugin_send_request(p, "shutdown", NULL);
    char *raw = wait_line_id(p, id, 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no shutdown reply");
    cJSON *j = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(j);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "result"), "ok")));
    cJSON_Delete(j);
    plugin_reap(p);
}

/* --- JSON accessors that assert --- */

static const char *str_at(cJSON *obj, const char *key) {
    const cJSON *it = obj ? cJSON_GetObjectItem(obj, key) : NULL;
    TEST_ASSERT_NOT_NULL_MESSAGE(it, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsString(it), key);
    return it->valuestring;
}

static int int_at(cJSON *obj, const char *key) {
    const cJSON *it = obj ? cJSON_GetObjectItem(obj, key) : NULL;
    TEST_ASSERT_NOT_NULL_MESSAGE(it, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsNumber(it), key);
    return (int)it->valuedouble;
}

static int bool_at(cJSON *obj, const char *key) {
    const cJSON *it = obj ? cJSON_GetObjectItem(obj, key) : NULL;
    TEST_ASSERT_NOT_NULL_MESSAGE(it, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsBool(it), key);
    return cJSON_IsTrue(it) ? 1 : 0;
}

/* --- fake_tg log --- */

typedef struct {
    cJSON **items;
    int count;
    int cap;
} LogEntries;

static void log_free(LogEntries *l) {
    for (int i = 0; i < l->count; i++) cJSON_Delete(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

static void log_load(LogEntries *l, const char *path) {
    log_free(l);
    char *text = read_whole(path);
    if (text == NULL) return;
    char *p = text;
    while (*p != '\0') {
        char *nl = strchr(p, '\n');
        if (nl != NULL) *nl = '\0';
        cJSON *j = cJSON_Parse(p);
        if (cJSON_IsObject(j)) {
            if (l->count >= l->cap) {
                const int next = l->cap == 0 ? 16 : l->cap * 2;
                cJSON **grown = realloc(l->items, (size_t)next * sizeof(cJSON *));
                if (grown == NULL) {
                    cJSON_Delete(j);
                    break;
                }
                l->items = grown;
                l->cap = next;
            }
            l->items[l->count++] = j;
        } else {
            cJSON_Delete(j);
        }
        if (nl == NULL) break;
        p = nl + 1;
    }
    free(text);
}

typedef cJSON *(*LogFindFn)(const LogEntries *, const char *, int);

static cJSON *log_find_type(const LogEntries *l, const char *type, int nth) {
    int seen = 0;
    for (int i = 0; i < l->count; i++) {
        const cJSON *t = cJSON_GetObjectItem(l->items[i], "type");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, type) != 0) continue;
        if (seen == nth) return l->items[i];
        seen++;
    }
    return NULL;
}

static cJSON *log_find_winsize(const LogEntries *l, const char *from, int nth) {
    int seen = 0;
    for (int i = 0; i < l->count; i++) {
        cJSON *e = l->items[i];
        const cJSON *t = cJSON_GetObjectItem(e, "type");
        const cJSON *f = cJSON_GetObjectItem(e, "from");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, "winsize") != 0) continue;
        if (!cJSON_IsString(f) || strcmp(f->valuestring, from) != 0) continue;
        if (seen == nth) return e;
        seen++;
    }
    return NULL;
}

static cJSON *log_find_recv_op(const LogEntries *l, const char *op, int nth) {
    int seen = 0;
    for (int i = 0; i < l->count; i++) {
        cJSON *e = l->items[i];
        const cJSON *t = cJSON_GetObjectItem(e, "type");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, "recv") != 0) continue;
        cJSON *parsed = cJSON_GetObjectItem(e, "parsed");
        const cJSON *op_item = cJSON_GetObjectItem(parsed, "op");
        if (!cJSON_IsString(op_item) || strcmp(op_item->valuestring, op) != 0) continue;
        if (seen == nth) return parsed;
        seen++;
    }
    return NULL;
}

static int wait_log_match(const char *path, LogFindFn fn, const char *key, int nth, int timeout_ms,
                          LogEntries *out) {
    const long end = now_ms() + timeout_ms;
    for (;;) {
        log_load(out, path);
        if (fn(out, key, nth) != NULL) return 1;
        if (now_ms() >= end) return 0;
        usleep(10000);
    }
}

/* --- Session helpers --- */

static void session_init(Plugin *p) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", 3);
    cJSON_AddStringToObject(params, "mode", "repl");
    const int id = plugin_send_request(p, "initialize", params);
    char *raw = wait_line_id(p, id, 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no initialize reply");
    cJSON *r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(r);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_NOT_NULL_MESSAGE(result, "initialize returned an error");
    TEST_ASSERT_EQUAL_STRING("media", str_at(result, "name"));
    TEST_ASSERT_EQUAL(3, int_at(result, "protocol_version"));
    cJSON_Delete(r);
}

static cJSON *make_ready(int cols, int rows, int term_cols, int term_rows, int cw, int ch) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "view", "v1");
    cJSON_AddNumberToObject(params, "cols", cols);
    cJSON_AddNumberToObject(params, "rows", rows);
    cJSON *pixels = cJSON_AddObjectToObject(params, "pixels");
    cJSON_AddNumberToObject(pixels, "cw", cw);
    cJSON_AddNumberToObject(pixels, "ch", ch);
    cJSON *terminal = cJSON_AddObjectToObject(params, "terminal");
    cJSON_AddNumberToObject(terminal, "cols", term_cols);
    cJSON_AddNumberToObject(terminal, "rows", term_rows);
    cJSON_AddBoolToObject(params, "focused", 0);
    cJSON *caps = cJSON_AddObjectToObject(params, "caps");
    cJSON_AddStringToObject(caps, "graphics", "kitty");
    cJSON_AddBoolToObject(caps, "remote", 0);
    cJSON_AddBoolToObject(caps, "shm", 0);
    cJSON_AddBoolToObject(caps, "raw", 0);
    cJSON_AddBoolToObject(caps, "png", 1);
    return params;
}

static cJSON *make_resize(int cols, int rows, int term_cols, int term_rows, int cw, int ch) {
    cJSON *params = make_ready(cols, rows, term_cols, term_rows, cw, ch);
    cJSON_DeleteItemFromObject(params, "focused");
    cJSON_DeleteItemFromObject(params, "caps");
    return params;
}

/* Runs /chart with fake tg, answers media/ready, and drains media/layout and
 * media/frame. Leaves the plugin running with view v1 open and one frame sent. */
static void begin_session(Plugin *p, int term_cols, int term_rows, int cw, int ch, int cols, int rows) {
    plugin_start(p, 1);
    session_init(p);

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", "chart");
    cJSON_AddStringToObject(params, "args", "{\"series\":[]}");
    const int id = plugin_send_request(p, "command/execute", params);
    char *raw = wait_line_id(p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "command did not reply in time");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(reply);
    TEST_ASSERT_EQUAL_STRING("rendering chart in view v1",
                             str_at(cJSON_GetObjectItem(reply, "result"), "output"));
    cJSON_Delete(reply);

    raw = wait_line_method(p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open");
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(open);
    cJSON *op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("v1", str_at(op, "view"));
    TEST_ASSERT_EQUAL(60, int_at(op, "cols"));
    TEST_ASSERT_EQUAL(12, int_at(op, "rows"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "title"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "kind"));
    cJSON_Delete(open);

    /* No tg serve child until core grants graphics in media/ready. */
    TEST_ASSERT_TRUE_MESSAGE(access(g_args_file, F_OK) != 0, "tg started before media/ready");

    plugin_notify(p, "media/ready", make_ready(cols, rows, term_cols, term_rows, cw, ch));

    raw = wait_line_method(p, "media/layout", 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout");
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    cJSON *lp = cJSON_GetObjectItem(layout, "params");
    TEST_ASSERT_EQUAL_STRING("v1", str_at(lp, "view"));
    TEST_ASSERT_EQUAL(cols, int_at(lp, "cols"));
    TEST_ASSERT_EQUAL(rows, int_at(lp, "rows"));
    cJSON_Delete(layout);

    raw = wait_line_method(p, "media/frame", 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/frame");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, strncmp(raw, MEDIA_NOTIFY_PREFIX, strlen(MEDIA_NOTIFY_PREFIX)),
                                  "media/frame key order changed");
    cJSON *frame = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(frame);
    cJSON *fp = cJSON_GetObjectItem(frame, "params");
    TEST_ASSERT_EQUAL_STRING("v1", str_at(fp, "view"));
    TEST_ASSERT_EQUAL(1, int_at(fp, "frame"));
    TEST_ASSERT_EQUAL_STRING("png", str_at(fp, "transport"));
    TEST_ASSERT_EQUAL_STRING(FAKE_PNG_B64, str_at(fp, "png"));
    TEST_ASSERT_EQUAL(1, int_at(fp, "width"));
    TEST_ASSERT_EQUAL(1, int_at(fp, "height"));
    TEST_ASSERT_EQUAL(cols, int_at(fp, "cols"));
    TEST_ASSERT_EQUAL(rows, int_at(fp, "rows"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(fp, "format"), "PNG frames carry no format key");
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(fp, "shm"), "the PNG path has no shm name");
    cJSON_Delete(frame);
}

/* --- Tests --- */

static void test_platform_hint_table(void) {
    TEST_ASSERT_EQUAL_STRING(
        "install tgk with brew install --cask tgk, then restart scaffold; tg doctor checks the install",
        tg_platform_hint("macos-arm64"));
    TEST_ASSERT_EQUAL_STRING(
        "install the tgk .deb for Debian/Ubuntu, then restart scaffold; tg doctor checks the install",
        tg_platform_hint("linux-debian"));
    TEST_ASSERT_EQUAL_STRING(
        "unpack the tgk Linux x86-64 tarball and put tg on PATH, then restart scaffold; tg doctor checks the install",
        tg_platform_hint("linux-x86_64"));
    TEST_ASSERT_EQUAL_STRING(
        "tgk has no Linux arm64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64",
        tg_platform_hint("linux-arm64"));
    TEST_ASSERT_EQUAL_STRING(
        "tgk has no macOS x86-64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64",
        tg_platform_hint("macos-x86_64"));
    const char *unsupported =
        "tgk has no build for this platform: media views need macOS arm64, Debian/Ubuntu or Linux x86-64";
    TEST_ASSERT_EQUAL_STRING(unsupported, tg_platform_hint("unsupported"));
    TEST_ASSERT_EQUAL_STRING(unsupported, tg_platform_hint("some-future-platform"));
    TEST_ASSERT_EQUAL_STRING(unsupported, tg_platform_hint(NULL));

    const char *platforms[] = {"macos-arm64", "macos-x86_64", "linux-debian",
                               "linux-x86_64", "linux-arm64", "unsupported"};
    for (size_t i = 0; i < sizeof(platforms) / sizeof(platforms[0]); i++) {
        const char *hint = tg_platform_hint(platforms[i]);
        TEST_ASSERT_NOT_NULL(hint);
        TEST_ASSERT_TRUE(strlen(hint) <= 200);
        TEST_ASSERT_NULL(strchr(hint, '\n'));
    }

    const char *id = tg_platform_id();
    TEST_ASSERT_NOT_NULL(id);
    int known = 0;
    for (size_t i = 0; i < sizeof(platforms) / sizeof(platforms[0]); i++) {
        if (strcmp(id, platforms[i]) == 0) known = 1;
    }
    TEST_ASSERT_TRUE_MESSAGE(known, id);
    TEST_ASSERT_EQUAL_STRING(tg_platform_hint(id), tg_hint());
}

static void test_manifest_refuses_host_2(void) {
    Plugin p;
    plugin_start(&p, 0);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", 2);
    cJSON_AddStringToObject(params, "mode", "repl");
    const int id = plugin_send_request(&p, "initialize", params);
    char *raw = wait_line_id(&p, id, 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no reply to initialize 2");
    cJSON *r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(r);
    cJSON *error = cJSON_GetObjectItem(r, "error");
    TEST_ASSERT_NOT_NULL_MESSAGE(error, "host 2 was accepted");
    TEST_ASSERT_EQUAL(-32602, int_at(error, "code"));
    TEST_ASSERT_NOT_NULL(strstr(str_at(error, "message"), "plugin protocol 3"));
    cJSON_Delete(r);

    session_init(&p);
    plugin_shutdown(&p);
}

static void test_manifest_missing_tg(void) {
    Plugin p;
    plugin_start(&p, 0);
    session_init(&p);
    /* session_init only checks name; ask again for the full manifest shape. */
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", 3);
    cJSON_AddStringToObject(params, "mode", "repl");
    const int id = plugin_send_request(&p, "initialize", params);
    char *raw = wait_line_id(&p, id, 3000);
    TEST_ASSERT_NOT_NULL(raw);
    cJSON *r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(r);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("media", str_at(result, "name"));
    TEST_ASSERT_EQUAL(3, int_at(result, "protocol_version"));
    TEST_ASSERT_NOT_NULL(str_at(result, "description"));
    const char *wanted[] = {"web", "chart", "image"};
    cJSON *commands = cJSON_GetObjectItem(result, "commands");
    TEST_ASSERT_TRUE(cJSON_IsArray(commands));
    TEST_ASSERT_EQUAL(3, cJSON_GetArraySize(commands));
    for (int i = 0; i < 3; i++) {
        cJSON *cmd = cJSON_GetArrayItem(commands, i);
        TEST_ASSERT_EQUAL_STRING(wanted[i], str_at(cmd, "name"));
        TEST_ASSERT_FALSE(bool_at(cmd, "turn"));
    }
    cJSON *cap = cJSON_GetObjectItem(cJSON_GetObjectItem(result, "capabilities"), "media");
    TEST_ASSERT_NOT_NULL(cap);
    TEST_ASSERT_EQUAL_STRING("missing", str_at(cap, "status"));
    const char *hint = str_at(cap, "hint");
    TEST_ASSERT_EQUAL_STRING(tg_platform_hint(tg_platform_id()), hint);
    TEST_ASSERT_TRUE(strlen(hint) <= 200);
    TEST_ASSERT_NULL(strchr(hint, '\n'));
    cJSON_Delete(r);

    /* /web with tg missing answers within the 5 s cap with the hint. */
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "web");
    cJSON_AddStringToObject(cmd, "args", "https://example.com");
    const int cid = plugin_send_request(&p, "command/execute", cmd);
    raw = wait_line_id(&p, cid, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "/web did not reply within 5 s");
    cJSON *cr = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(cr);
    cJSON *cres = cJSON_GetObjectItem(cr, "result");
    TEST_ASSERT_NOT_NULL(cres);
    TEST_ASSERT_EQUAL_STRING(hint, str_at(cres, "error"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(cres, "output"));
    cJSON_Delete(cr);

    plugin_shutdown(&p);
}

static void test_manifest_ready_tg(void) {
    Plugin p;
    plugin_start(&p, 1);
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", 3);
    cJSON_AddStringToObject(params, "mode", "repl");
    const int id = plugin_send_request(&p, "initialize", params);
    char *raw = wait_line_id(&p, id, 3000);
    TEST_ASSERT_NOT_NULL(raw);
    cJSON *r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(r);
    cJSON *cap = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "capabilities"), "media");
    TEST_ASSERT_NOT_NULL(cap);
    TEST_ASSERT_EQUAL_STRING("ready", str_at(cap, "status"));
    const cJSON *hint = cJSON_GetObjectItem(cap, "hint");
    TEST_ASSERT_TRUE(hint == NULL || (cJSON_IsString(hint) && hint->valuestring[0] == '\0'));
    cJSON_Delete(r);
    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve started without a view");
    plugin_shutdown(&p);
}

static void test_command_validation_errors(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "chart");
    cJSON_AddStringToObject(cmd, "args", "not json");
    int id = plugin_send_request(&p, "command/execute", cmd);
    char *raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "/chart did not reply within 5 s");
    cJSON *r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_EQUAL_STRING("/chart needs a JSON object or array", str_at(cJSON_GetObjectItem(r, "result"), "error"));
    cJSON_Delete(r);

    cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "image");
    cJSON_AddStringToObject(cmd, "args", "/nonexistent/scaffold-media-test.png");
    id = plugin_send_request(&p, "command/execute", cmd);
    raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "/image did not reply within 5 s");
    r = cJSON_Parse(raw);
    free(raw);
    const char *err = str_at(cJSON_GetObjectItem(r, "result"), "error");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, strncmp(err, "no such file:", 13), err);
    cJSON_Delete(r);

    cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "web");
    cJSON_AddStringToObject(cmd, "args", "   ");
    id = plugin_send_request(&p, "command/execute", cmd);
    raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL(raw);
    r = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_EQUAL_STRING("usage: /web <url>", str_at(cJSON_GetObjectItem(r, "result"), "error"));
    cJSON_Delete(r);

    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve started without media/ready");
    plugin_shutdown(&p);
}

static void test_fake_tg_hello_ratio_two(void) {
    Plugin p;
    begin_session(&p, 100, 40, 12, 23, 40, 8);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_type, "hello", 0, 3000, &l),
                             "fake tg never logged hello");
    cJSON *hello = cJSON_GetObjectItem(log_find_type(&l, "hello", 0), "event");
    TEST_ASSERT_NOT_NULL(hello);
    cJSON *cell = cJSON_GetObjectItem(hello, "cell");
    TEST_ASSERT_EQUAL(12, int_at(cell, "width"));
    TEST_ASSERT_EQUAL(23, int_at(cell, "height"));
    TEST_ASSERT_EQUAL(2, int_at(hello, "ratio"));

    cJSON *ws = log_find_winsize(&l, "start", 0);
    TEST_ASSERT_NOT_NULL(ws);
    TEST_ASSERT_EQUAL(100, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(40, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1200, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(920, int_at(ws, "ypixel"));
    TEST_ASSERT_EQUAL(2, int_at(ws, "ratio"));
    log_free(&l);

    plugin_shutdown(&p);
}

static void test_fake_tg_full_session(void) {
    Plugin p;
    begin_session(&p, 100, 40, 10, 20, 40, 8);

    /* The winsize the plugin gave the pty is the terminal geometry (100x40
     * cells of 10x20 px), never the 40x8 view budget in media/ready. */
    cJSON *args = wait_json_file(g_args_file, 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(args, "fake_tg wrote no args file");
    TEST_ASSERT_EQUAL(100, int_at(args, "ws_col"));
    TEST_ASSERT_EQUAL(40, int_at(args, "ws_row"));
    TEST_ASSERT_EQUAL(1000, int_at(args, "ws_xpixel"));
    TEST_ASSERT_EQUAL(800, int_at(args, "ws_ypixel"));
    cJSON_Delete(args);

    g_fake_pid = wait_pid_file(g_pid_file, 2000);
    TEST_ASSERT_TRUE(g_fake_pid > 0);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "fake tg never received open");

    cJSON *ws = log_find_winsize(&l, "start", 0);
    TEST_ASSERT_NOT_NULL(ws);
    TEST_ASSERT_EQUAL(100, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(40, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1000, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(800, int_at(ws, "ypixel"));
    TEST_ASSERT_EQUAL(10, int_at(ws, "cell_width"));
    TEST_ASSERT_EQUAL(20, int_at(ws, "cell_height"));

    cJSON *hello_entry = log_find_type(&l, "hello", 0);
    TEST_ASSERT_NOT_NULL(hello_entry);
    cJSON *hello = cJSON_GetObjectItem(hello_entry, "event");
    TEST_ASSERT_EQUAL_STRING("1.3", str_at(hello, "protocol"));
    TEST_ASSERT_EQUAL_STRING("0.2.0", str_at(hello, "version"));
    TEST_ASSERT_EQUAL(10, int_at(cJSON_GetObjectItem(hello, "cell"), "width"));
    TEST_ASSERT_EQUAL(20, int_at(cJSON_GetObjectItem(hello, "cell"), "height"));
    TEST_ASSERT_EQUAL(1, int_at(hello, "ratio")); /* 20 px cell < 23 px threshold */
    TEST_ASSERT_FALSE(bool_at(hello, "p3"));

    /* The op order: one theme (dark, motion true, no background), one frames
     * {as:"png", limit:2097152}, then the open — all before the first frame. */
    int theme_idx = -1, frames_idx = -1, open_idx = -1;
    int theme_count = 0, frames_count = 0, open_count = 0;
    for (int i = 0; i < l.count; i++) {
        cJSON *e = l.items[i];
        const cJSON *t = cJSON_GetObjectItem(e, "type");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, "recv") != 0) continue;
        cJSON *parsed = cJSON_GetObjectItem(e, "parsed");
        const char *op = str_at(parsed, "op");
        if (strcmp(op, "theme") == 0) {
            theme_count++;
            if (theme_idx < 0) theme_idx = i;
        } else if (strcmp(op, "frames") == 0) {
            frames_count++;
            if (frames_idx < 0) frames_idx = i;
        } else if (strcmp(op, "open") == 0) {
            open_count++;
            if (open_idx < 0) open_idx = i;
        }
    }
    TEST_ASSERT_EQUAL(1, theme_count);
    TEST_ASSERT_EQUAL(1, frames_count);
    TEST_ASSERT_EQUAL(1, open_count);
    TEST_ASSERT_TRUE_MESSAGE(theme_idx < frames_idx && frames_idx < open_idx,
                             "theme, frames and open were not sent in order");

    cJSON *theme = log_find_recv_op(&l, "theme", 0);
    TEST_ASSERT_EQUAL_STRING("dark", str_at(theme, "scheme"));
    TEST_ASSERT_TRUE(bool_at(theme, "motion"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(theme, "background"), "unset background must be omitted");

    cJSON *frames = log_find_recv_op(&l, "frames", 0);
    TEST_ASSERT_EQUAL_STRING("png", str_at(frames, "as"));
    TEST_ASSERT_EQUAL(2097152, int_at(frames, "limit"));

    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_EQUAL_STRING("v1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(40, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(8, int_at(open, "rows"));
    TEST_ASSERT_EQUAL_STRING("visible", str_at(open, "activity"));
    cJSON *spec = cJSON_GetObjectItem(open, "spec");
    TEST_ASSERT_TRUE(cJSON_IsObject(spec));
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(spec, "chart"));
    log_free(&l);

    /* ack echoes frame number and both flags (not swapped). */
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "view", "v1");
    cJSON_AddNumberToObject(ack, "frame", 3);
    cJSON_AddBoolToObject(ack, "shown", 1);
    cJSON_AddBoolToObject(ack, "credit", 0);
    plugin_notify(&p, "media/ack", ack);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "ack", 0, 3000, &l), "no ack");
    cJSON *a = log_find_recv_op(&l, "ack", 0);
    TEST_ASSERT_EQUAL_STRING("v1", str_at(a, "view"));
    TEST_ASSERT_EQUAL(3, int_at(a, "frame"));
    TEST_ASSERT_TRUE(bool_at(a, "shown"));
    TEST_ASSERT_FALSE(bool_at(a, "credit"));
    log_free(&l);

    ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "view", "v1");
    cJSON_AddNumberToObject(ack, "frame", 4);
    cJSON_AddBoolToObject(ack, "shown", 0);
    cJSON_AddBoolToObject(ack, "credit", 1);
    plugin_notify(&p, "media/ack", ack);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "ack", 1, 3000, &l), "no second ack");
    a = log_find_recv_op(&l, "ack", 1);
    TEST_ASSERT_EQUAL(4, int_at(a, "frame"));
    TEST_ASSERT_FALSE(bool_at(a, "shown"));
    TEST_ASSERT_TRUE(bool_at(a, "credit"));
    log_free(&l);

    /* media/theme produces a complete second tg theme op. */
    cJSON *theme_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(theme_msg, "scheme", "light");
    cJSON_AddStringToObject(theme_msg, "background", "#112233");
    cJSON_AddBoolToObject(theme_msg, "motion", 0);
    plugin_notify(&p, "media/theme", theme_msg);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "theme", 1, 3000, &l),
                             "no second theme op");
    theme = log_find_recv_op(&l, "theme", 1);
    TEST_ASSERT_EQUAL_STRING("light", str_at(theme, "scheme"));
    TEST_ASSERT_EQUAL_STRING("#112233", str_at(theme, "background"));
    TEST_ASSERT_FALSE(bool_at(theme, "motion"));
    log_free(&l);
    /* fake_tg answers a later theme op with a theme event, which the plugin
     * notes in tg-serve.log. */
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "event theme ignored", 2000),
                             "theme event was not logged");

    /* A null background is omitted (tg would otherwise keep/clear it wrongly). */
    theme_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(theme_msg, "scheme", "light");
    cJSON_AddNullToObject(theme_msg, "background");
    cJSON_AddBoolToObject(theme_msg, "motion", 1);
    plugin_notify(&p, "media/theme", theme_msg);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "theme", 2, 3000, &l),
                             "no third theme op");
    theme = log_find_recv_op(&l, "theme", 2);
    TEST_ASSERT_EQUAL_STRING("light", str_at(theme, "scheme"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(theme, "background"));
    TEST_ASSERT_TRUE(bool_at(theme, "motion"));
    log_free(&l);

    /* A media/resize with only the block budget changed leaves the pty
     * winsize untouched. */
    plugin_notify(&p, "media/resize", make_resize(30, 6, 100, 40, 10, 20));
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "resize", 0, 3000, &l),
                             "no tg resize for the block budget");
    cJSON *rz = log_find_recv_op(&l, "resize", 0);
    TEST_ASSERT_EQUAL_STRING("v1", str_at(rz, "view"));
    TEST_ASSERT_EQUAL(30, int_at(rz, "cols"));
    TEST_ASSERT_EQUAL(6, int_at(rz, "rows"));
    log_free(&l);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_winsize, "resize", 0, 3000, &l),
                             "fake tg did not re-read its tty on resize");
    ws = log_find_winsize(&l, "resize", 0);
    TEST_ASSERT_EQUAL(100, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(40, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1000, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(800, int_at(ws, "ypixel"));
    log_free(&l);
    char *raw = wait_line_method(&p, "media/layout", 3000);
    TEST_ASSERT_NOT_NULL(raw);
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_EQUAL(30, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    TEST_ASSERT_EQUAL(6, int_at(cJSON_GetObjectItem(layout, "params"), "rows"));
    cJSON_Delete(layout);

    /* A media/resize whose terminal geometry changed sets the pty winsize
     * (TIOCSWINSZ) and then resizes tg. */
    plugin_notify(&p, "media/resize", make_resize(50, 12, 120, 36, 12, 23));
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "resize", 1, 3000, &l),
                             "no second tg resize");
    rz = log_find_recv_op(&l, "resize", 1);
    TEST_ASSERT_EQUAL(50, int_at(rz, "cols"));
    TEST_ASSERT_EQUAL(12, int_at(rz, "rows"));
    log_free(&l);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_winsize, "resize", 1, 3000, &l),
                             "pty winsize did not change");
    ws = log_find_winsize(&l, "resize", 1);
    TEST_ASSERT_EQUAL(120, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(36, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1440, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(828, int_at(ws, "ypixel"));
    TEST_ASSERT_EQUAL(12, int_at(ws, "cell_width"));
    TEST_ASSERT_EQUAL(23, int_at(ws, "cell_height"));
    TEST_ASSERT_EQUAL(2, int_at(ws, "ratio"));
    log_free(&l);
    raw = wait_line_method(&p, "media/layout", 3000);
    TEST_ASSERT_NOT_NULL(raw);
    layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_EQUAL(50, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    TEST_ASSERT_EQUAL(12, int_at(cJSON_GetObjectItem(layout, "params"), "rows"));
    cJSON_Delete(layout);

    /* Limits: the plugin raised its own soft limits to the unlimited hard ones
     * before spawning fake_tg, which inherited them. */
    log_load(&l, g_tg_log);
    cJSON *lim = log_find_type(&l, "limits", 0);
    TEST_ASSERT_NOT_NULL(lim);
    TEST_ASSERT_EQUAL(-1, int_at(lim, "cpu_hard"));
    TEST_ASSERT_EQUAL(-1, int_at(lim, "cpu_soft"));
    TEST_ASSERT_EQUAL(-1, int_at(lim, "as_hard"));
    TEST_ASSERT_EQUAL(-1, int_at(lim, "as_soft"));
    TEST_ASSERT_EQUAL(-1, int_at(lim, "fsize_hard"));
    TEST_ASSERT_EQUAL(-1, int_at(lim, "fsize_soft"));
    log_free(&l);

    /* Closing the block sends tg close. */
    cJSON *close_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(close_msg, "view", "v1");
    plugin_notify(&p, "media/close", close_msg);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l), "no tg close");
    cJSON *cl = log_find_recv_op(&l, "close", 0);
    TEST_ASSERT_EQUAL_STRING("v1", str_at(cl, "view"));
    log_free(&l);

    /* Shutdown kills and reaps the fake tg child. */
    const pid_t fake_pid = g_fake_pid;
    plugin_shutdown(&p);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone(fake_pid, 3000), "fake tg outlived the plugin");
    g_fake_pid = 0;
}

/* --- fake_tg fixture itself --- */

static pid_t spawn_fake(char *const argv[], int use_setsid, int *in_fd, int *out_fd) {
    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) return -1;
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (use_setsid) setsid(); /* no controlling terminal -> 16x34 fallback */
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        setenv("FAKE_TG_LOG", g_direct_log, 1);
        setenv("FAKE_TG_PID_FILE", g_pid_file, 1);
        setenv("FAKE_TG_ARGS_FILE", g_args_file, 1);
        execv(FIXTURE_PATH, argv);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    *in_fd = in_pipe[1];
    *out_fd = out_pipe[0];
    return pid;
}

static int spawn_wait(pid_t pid, int ms) {
    const long end = now_ms() + ms;
    int status = 0;
    while (now_ms() < end) {
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

static void test_fake_tg_no_ctty_fallback_and_args(void) {
    /* --version answers like the real binary (the plugin probes it). */
    int in_fd = -1, out_fd = -1;
    char *version_argv[] = {(char *)FIXTURE_PATH, "--version", NULL};
    pid_t pid = spawn_fake(version_argv, 0, &in_fd, &out_fd);
    TEST_ASSERT_TRUE(pid > 0);
    close(in_fd);
    const int have_version = read_line(out_fd, g_line, sizeof(g_line), 2000);
    TEST_ASSERT_GREATER_THAN(0, have_version);
    TEST_ASSERT_EQUAL_STRING("Version: 0.2.0", g_line);
    close(out_fd);
    TEST_ASSERT_EQUAL_INT(0, WEXITSTATUS(spawn_wait(pid, 2000)));

    /* Anything but serve / --version is rejected. */
    char *bad_argv[] = {(char *)FIXTURE_PATH, "doctor", NULL};
    pid = spawn_fake(bad_argv, 0, &in_fd, &out_fd);
    TEST_ASSERT_TRUE(pid > 0);
    close(in_fd);
    close(out_fd);
    const int bad_status = spawn_wait(pid, 2000);
    TEST_ASSERT_TRUE(WIFEXITED(bad_status));
    TEST_ASSERT_TRUE(WEXITSTATUS(bad_status) != 0);

    /* With no controlling terminal: cell 16x34, ratio 2 (34 >= 23). */
    char *serve_argv[] = {(char *)FIXTURE_PATH, "serve", "--cache=/tmp/ignored", NULL};
    pid = spawn_fake(serve_argv, 1, &in_fd, &out_fd);
    TEST_ASSERT_TRUE(pid > 0);
    const int have_hello = read_line(out_fd, g_line, sizeof(g_line), 2000);
    TEST_ASSERT_GREATER_THAN(0, have_hello);
    cJSON *hello = cJSON_Parse(g_line);
    TEST_ASSERT_NOT_NULL(hello);
    TEST_ASSERT_EQUAL_STRING("hello", str_at(hello, "event"));
    TEST_ASSERT_EQUAL_STRING("1.3", str_at(hello, "protocol"));
    TEST_ASSERT_EQUAL_STRING("0.2.0", str_at(hello, "version"));
    cJSON *cell = cJSON_GetObjectItem(hello, "cell");
    TEST_ASSERT_EQUAL(16, int_at(cell, "width"));
    TEST_ASSERT_EQUAL(34, int_at(cell, "height"));
    TEST_ASSERT_EQUAL(2, int_at(hello, "ratio"));
    TEST_ASSERT_FALSE(bool_at(hello, "p3"));
    cJSON_Delete(hello);
    close(in_fd); /* EOF exits 0 */
    close(out_fd);
    const int status = spawn_wait(pid, 3000);
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fake_tg did not exit 0 on EOF");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_platform_hint_table);
    RUN_TEST(test_manifest_refuses_host_2);
    RUN_TEST(test_manifest_missing_tg);
    RUN_TEST(test_manifest_ready_tg);
    RUN_TEST(test_command_validation_errors);
    RUN_TEST(test_fake_tg_no_ctty_fallback_and_args);
    RUN_TEST(test_fake_tg_hello_ratio_two);
    RUN_TEST(test_fake_tg_full_session);
    return UNITY_END();
}
