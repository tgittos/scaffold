/*
 * The media plugin driven over stdio against the compiled `fake_tg` fixture.
 *
 * fake_tg models `tg serve` (protocol 1.3, PNG frames): it reads its
 * controlling tty for the pty winsize, computes hello, logs every op it
 * receives and answers open/resize/close/theme/snapshot. The plugin is started
 * with a temp PATH holding the fake as `tg` (or an empty dir for the missing
 * case), a temp SCAFFOLD_HOME and the soft rlimits core gives a plugin, so the
 * test can assert the plugin raised its own limits before spawning tg.
 *
 * The plugin declares no slash commands: the model's tools are media_chart,
 * media_web, media_image and media_close, called here with `tool/execute`.
 * A `snapshot: true` call is driven the way core drives it: the test answers
 * the plugin's media/open with a media/ready (or, in headless modes, sends
 * nothing at all) and checks the PNG file the plugin wrote and the image.path
 * JSON it replied with.
 *
 * A graphics:none `media/ready` (the interactive plain sink) is covered too:
 * a live view spawns no tg serve, and a `snapshot: true` call spawns tg with
 * activity `hidden` and sends no layout, frame or ack.
 *
 * The frames fake_tg serves are generated 1200x12 PNGs (fixtures/media/
 * fake_png.h): their base64 is 76,908 chars, over the plugin's 64 KiB
 * TG_LINE_START, so every frame here rides the line buffer's growth path and
 * is checked to arrive byte for byte. One test asks for a 1200x1400 frame
 * instead, whose base64 is over the plugin's 8 MiB TG_LINE_CAP, and checks
 * that line is dropped and the client carries on; another asks for a
 * 2400x1400 one, whose skipped remainder is itself over the buffer, and checks
 * the reader resyncs on its newline rather than taking a zero-byte read for
 * EOF. One snapshot is answered with a `png` that is not a PNG, which must be
 * refused without writing a file.
 */
#define _GNU_SOURCE
#include "unity/unity.h"
#include "plugins/media/tg_probe.h"
#include "test/plugin/fixtures/media/fake_png.h"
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
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_PATH "out/plugins/media"
#define FIXTURE_PATH "test/plugin/fixtures/media/fake_tg"

#define MEDIA_NOTIFY_PREFIX "{\"jsonrpc\":\"2.0\",\"method\":\"media/"

static char g_root[128];
static char g_bin[PATH_MAX];
static char g_empty[PATH_MAX];
static char g_home[PATH_MAX];
static char g_scaffold_home[PATH_MAX];
static char g_snap_dir[PATH_MAX + 64];
static char g_args_file[PATH_MAX + 64];
static char g_tg_log[PATH_MAX + 64];
static char g_pid_file[PATH_MAX + 64];
static char g_direct_log[PATH_MAX + 64];
static char g_tg_serve_log[PATH_MAX + 64];
static pid_t g_plugin_pid;
static pid_t g_fake_pid;
/* FAKE_TG_FRAME for the next plugin_start(), empty for fake_tg's default. */
static char g_fake_frame[32];
/* fake_tg modes for the next plugin_start(). */
static int g_fake_no_snapshot;
static int g_fake_no_frame;
static int g_fake_snapshot_non_png;
/* FAKE_TG_HELLO_DELAY_MS for the next plugin_start(): fake_tg sleeps this long
 * before its hello, so core notifications can arrive before tg is ready. */
static int g_fake_hello_delay_ms;
/* FAKE_TG_SCALE for the next plugin_start(): fake_tg reports this ratio
 * instead of the cell-height threshold (empty for the threshold). */
static char g_fake_scale[16];
/* The hard limits this process (and so every plugin child it forks) starts
 * with: -1 for unlimited. A runner may cap them, so the raised soft limits
 * are checked against these rather than assumed to be unlimited. */
static long long g_hard_cpu;
static long long g_hard_as;
static long long g_hard_fsize;

static long long hard_limit_of(int resource) {
    struct rlimit lim;
    if (getrlimit(resource, &lim) != 0) return -2;
    return lim.rlim_max == RLIM_INFINITY ? -1 : (long long)lim.rlim_max;
}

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

static int write_text_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fputs(text, f);
    fclose(f);
    return 0;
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
    snprintf(g_snap_dir, sizeof(g_snap_dir), "%s/cache/media-snapshots", g_scaffold_home);
    snprintf(g_args_file, sizeof(g_args_file), "%s/fake-args.json", g_root);
    snprintf(g_tg_log, sizeof(g_tg_log), "%s/fake-tg.log", g_root);
    snprintf(g_pid_file, sizeof(g_pid_file), "%s/fake-tg.pid", g_root);
    snprintf(g_direct_log, sizeof(g_direct_log), "%s/direct.log", g_root);
    snprintf(g_tg_serve_log, sizeof(g_tg_serve_log), "%s/logs/tg-serve.log", g_scaffold_home);
    g_fake_frame[0] = '\0';
    g_fake_no_snapshot = 0;
    g_fake_no_frame = 0;
    g_fake_snapshot_non_png = 0;
    g_fake_hello_delay_ms = 0;
    g_fake_scale[0] = '\0';
    g_hard_cpu = hard_limit_of(RLIMIT_CPU);
    g_hard_as = hard_limit_of(RLIMIT_AS);
    g_hard_fsize = hard_limit_of(RLIMIT_FSIZE);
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

/* The rlimits a plugin gated by core sees before it raises its own: capped
 * soft limits, and the hard limits it inherited (unlimited in the devcontainer;
 * a runner that caps them leaves them capped). */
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
        if (g_fake_frame[0] != '\0') setenv("FAKE_TG_FRAME", g_fake_frame, 1);
        if (g_fake_no_snapshot) setenv("FAKE_TG_NO_SNAPSHOT", "1", 1);
        if (g_fake_no_frame) setenv("FAKE_TG_NO_FRAME", "1", 1);
        if (g_fake_snapshot_non_png) setenv("FAKE_TG_SNAPSHOT_NON_PNG", "1", 1);
        if (g_fake_hello_delay_ms > 0) {
            char delay[32];
            snprintf(delay, sizeof(delay), "%d", g_fake_hello_delay_ms);
            setenv("FAKE_TG_HELLO_DELAY_MS", delay, 1);
        }
        if (g_fake_scale[0] != '\0') setenv("FAKE_TG_SCALE", g_fake_scale, 1);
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

static long long ll_at(cJSON *obj, const char *key) {
    const cJSON *it = obj ? cJSON_GetObjectItem(obj, key) : NULL;
    TEST_ASSERT_NOT_NULL_MESSAGE(it, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsNumber(it), key);
    return (long long)it->valuedouble;
}

/* Unity's double assertion is a no-op unless UNITY_INCLUDE_DOUBLE is set, so
 * numeric JSON fields are compared here instead (tolerance 1e-9). */
static void assert_number_at(cJSON *obj, const char *key, double want) {
    const cJSON *it = obj ? cJSON_GetObjectItem(obj, key) : NULL;
    TEST_ASSERT_NOT_NULL_MESSAGE(it, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsNumber(it), key);
    const double got = it->valuedouble;
    TEST_ASSERT_TRUE_MESSAGE(got >= want - 1e-9 && got <= want + 1e-9, key);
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

static int log_count_recv_op(const LogEntries *l, const char *op) {
    int n = 0;
    for (int i = 0; i < l->count; i++) {
        cJSON *e = l->items[i];
        const cJSON *t = cJSON_GetObjectItem(e, "type");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, "recv") != 0) continue;
        const cJSON *op_item = cJSON_GetObjectItem(cJSON_GetObjectItem(e, "parsed"), "op");
        if (cJSON_IsString(op_item) && strcmp(op_item->valuestring, op) == 0) n++;
    }
    return n;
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

/* --- The PNG fixtures --- */

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* Strict base64 decode: a length that is not a multiple of 4, a stray
 * character, padding anywhere but the last group or a lone '=' in slot 2 is
 * malformed. Returns the decoded length, or 0 for a malformed string. */
static size_t b64_decode(const char *text, unsigned char *out, size_t cap) {
    const size_t n = strlen(text);
    if (n == 0 || n % 4 != 0) return 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        const int last = i + 4 == n;
        int v[4];
        for (int k = 0; k < 4; k++) {
            const char c = text[i + k];
            if (c == '=') {
                if (!last || k < 2) return 0;
                v[k] = -1;
            } else {
                v[k] = b64_val(c);
                if (v[k] < 0) return 0;
            }
        }
        if (v[2] < 0 && v[3] >= 0) return 0; /* "x=y=" is malformed */
        const unsigned triple = ((unsigned)v[0] << 18) | ((unsigned)v[1] << 12) |
                                ((unsigned)(v[2] < 0 ? 0 : v[2]) << 6) | (unsigned)(v[3] < 0 ? 0 : v[3]);
        const size_t take = 3 - (size_t)(v[2] < 0) - (size_t)(v[3] < 0);
        if (o + take > cap) return 0;
        for (size_t k = 0; k < take; k++) out[o++] = (unsigned char)(triple >> (16 - 8 * k));
    }
    return o;
}

/* Verifies `png` is a well-formed PNG of fake_tg's frame: every chunk CRC,
 * the IHDR, and the uncompressed IDAT against the fixture's scanlines. */
static void assert_png_is_fixture_frame(const unsigned char *png, size_t len, size_t width, size_t height) {
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    TEST_ASSERT_TRUE_MESSAGE(len > 8, "frame is too short to be a PNG");
    TEST_ASSERT_EQUAL_MEMORY(signature, png, 8);
    unsigned char *idat = malloc(len);
    TEST_ASSERT_NOT_NULL(idat);
    size_t idat_len = 0, at = 8;
    int saw_ihdr = 0, saw_iend = 0;
    while (at + 12 <= len && !saw_iend) {
        const unsigned chunk_len = fake_png_u32(png + at);
        const char *type = (const char *)(png + at + 4);
        TEST_ASSERT_TRUE_MESSAGE(at + 12 + chunk_len <= len, "a chunk runs past the end of the frame");
        TEST_ASSERT_EQUAL_MESSAGE(fake_png_crc32(png + at + 4, 4 + chunk_len), fake_png_u32(png + at + 8 + chunk_len),
                                  "chunk CRC");
        if (memcmp(type, "IHDR", 4) == 0) {
            TEST_ASSERT_EQUAL_UINT(13, chunk_len);
            TEST_ASSERT_EQUAL_UINT((unsigned)width, fake_png_u32(png + at + 8));
            TEST_ASSERT_EQUAL_UINT((unsigned)height, fake_png_u32(png + at + 12));
            TEST_ASSERT_EQUAL_UINT(8, png[at + 16]); /* bit depth */
            TEST_ASSERT_EQUAL_UINT(6, png[at + 17]); /* colour type: RGBA */
            saw_ihdr = 1;
        } else if (memcmp(type, "IDAT", 4) == 0) {
            memcpy(idat + idat_len, png + at + 8, chunk_len);
            idat_len += chunk_len;
        } else if (memcmp(type, "IEND", 4) == 0) {
            saw_iend = 1;
        }
        at += 12 + chunk_len;
    }
    TEST_ASSERT_TRUE_MESSAGE(saw_ihdr, "no IHDR chunk");
    TEST_ASSERT_TRUE_MESSAGE(saw_iend, "no IEND chunk");
    TEST_ASSERT_EQUAL_size_t_MESSAGE(len, at, "bytes after IEND");

    /* IDAT is a zlib stream of stored deflate blocks; inflate it by hand. */
    const size_t raw_size = fake_png_raw_size(width, height);
    TEST_ASSERT_TRUE_MESSAGE(idat_len > 6, "IDAT is too short");
    TEST_ASSERT_EQUAL_UINT(0x78, idat[0]); /* deflate, 32 KiB window */
    TEST_ASSERT_EQUAL_UINT(0, ((unsigned)idat[0] * 256u + idat[1]) % 31u);
    unsigned char *raw = malloc(raw_size);
    unsigned char *want = malloc(raw_size);
    TEST_ASSERT_NOT_NULL(raw);
    TEST_ASSERT_NOT_NULL(want);
    size_t raw_len = 0, i = 2;
    int final = 0;
    while (!final) {
        TEST_ASSERT_TRUE_MESSAGE(i + 5 <= idat_len - 4, "deflate block header runs past IDAT");
        final = idat[i] & 1;
        TEST_ASSERT_EQUAL_UINT(0, (idat[i] >> 1) & 3); /* stored, not compressed */
        const unsigned block_len = (unsigned)idat[i + 1] | ((unsigned)idat[i + 2] << 8);
        const unsigned nlen = (unsigned)idat[i + 3] | ((unsigned)idat[i + 4] << 8);
        TEST_ASSERT_EQUAL_UINT(0xffff, nlen ^ block_len);
        i += 5;
        TEST_ASSERT_TRUE_MESSAGE(i + block_len <= idat_len - 4, "deflate block runs past IDAT");
        TEST_ASSERT_TRUE_MESSAGE(raw_len + block_len <= raw_size, "inflated data is larger than the frame");
        memcpy(raw + raw_len, idat + i, block_len);
        raw_len += block_len;
        i += block_len;
    }
    TEST_ASSERT_EQUAL_size_t(raw_size, raw_len);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(i + 4, idat_len, "trailing IDAT bytes");
    TEST_ASSERT_EQUAL_UINT32((UNITY_UINT32)fake_png_adler32(raw, raw_len), fake_png_u32(idat + i));
    fake_png_raw(want, width, height);
    for (size_t k = 0; k < raw_size; k++) {
        if (want[k] != raw[k]) {
            char msg[96];
            snprintf(msg, sizeof(msg), "scanline byte %zu: fixture %u, frame %u", k, (unsigned)want[k],
                     (unsigned)raw[k]);
            TEST_FAIL_MESSAGE(msg);
        }
    }
    free(want);
    free(raw);
    free(idat);
}

/* The media/frame `png` field carries fake_tg's whole default frame: the
 * full-length base64, decoding to exactly the PNG the fixture built. */
static void assert_frame_png(cJSON *params) {
    const char *b64 = str_at(params, "png");
    const size_t want_len = fake_png_bytes(FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(fake_png_b64_len(FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT), strlen(b64),
                                     "media/frame png is not the whole frame");
    unsigned char *got = malloc(want_len);
    unsigned char *want = malloc(want_len);
    unsigned char *raw = malloc(fake_png_raw_size(FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT));
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_NOT_NULL(want);
    TEST_ASSERT_NOT_NULL(raw);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(want_len, b64_decode(b64, got, want_len), "media/frame png is not base64");
    fake_png_raw(raw, FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT);
    TEST_ASSERT_EQUAL_size_t(want_len, fake_png_build(want, want_len, raw, FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT));
    for (size_t i = 0; i < want_len; i++) {
        if (got[i] != want[i]) {
            char msg[96];
            snprintf(msg, sizeof(msg), "png byte %zu: fixture %u, frame %u", i, (unsigned)want[i], (unsigned)got[i]);
            TEST_FAIL_MESSAGE(msg);
        }
    }
    assert_png_is_fixture_frame(got, want_len, FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT);
    free(raw);
    free(want);
    free(got);
}

/* The file at `path` is exactly the fixture PNG of `width` x `height`, in
 * mode 0600. */
static void assert_file_is_png_fixture(const char *path, size_t width, size_t height) {
    struct stat st;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, stat(path, &st), path);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0600, (int)(st.st_mode & 0777), "snapshot file mode");
    const size_t want_len = fake_png_bytes(width, height);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(want_len, (size_t)st.st_size, "PNG file size");
    char *got = read_whole(path);
    TEST_ASSERT_NOT_NULL(got);
    unsigned char *want = malloc(want_len);
    unsigned char *raw = malloc(fake_png_raw_size(width, height));
    TEST_ASSERT_NOT_NULL(want);
    TEST_ASSERT_NOT_NULL(raw);
    fake_png_raw(raw, width, height);
    TEST_ASSERT_EQUAL_size_t(want_len, fake_png_build(want, want_len, raw, width, height));
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(want, got, want_len, path);
    assert_png_is_fixture_frame((const unsigned char *)got, want_len, width, height);
    free(raw);
    free(want);
    free(got);
}

/* The core predicate image_attachment_tool_result_size() (lib/network/
 * image_attachment.c): the result text is a JSON object whose `image.path` is
 * a string with a supported image extension (.png maps to image/png) naming
 * an existing file no larger than IMAGE_ATTACHMENT_MAX_SIZE (20 MB). Replicated
 * here because this test binary does not link core. */
static size_t core_image_attachment_size(const char *content) {
    if (content == NULL || strstr(content, "\"image\"") == NULL) return 0;
    cJSON *root = cJSON_Parse(content);
    cJSON *image = root ? cJSON_GetObjectItem(root, "image") : NULL;
    cJSON *path = image ? cJSON_GetObjectItem(image, "path") : NULL;
    size_t size = 0;
    if (cJSON_IsString(path)) {
        const char *ext = strrchr(path->valuestring, '.');
        struct stat st;
        if (ext != NULL && strcasecmp(ext, ".png") == 0 && stat(path->valuestring, &st) == 0 && st.st_size > 0 &&
            (size_t)st.st_size <= 20 * 1024 * 1024) {
            size = ((size_t)st.st_size + 2) / 3 * 4 + 256;
        }
    }
    cJSON_Delete(root);
    return size;
}

/* --- Session helpers --- */

/* initialize with `mode`; returns the parsed reply (caller frees) after
 * checking the manifest's name and protocol version. */
static cJSON *initialize_reply(Plugin *p, const char *mode) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", 3);
    cJSON_AddStringToObject(params, "mode", mode);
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
    return r;
}

static void session_init_mode(Plugin *p, const char *mode) {
    cJSON_Delete(initialize_reply(p, mode));
}

static void session_init(Plugin *p) { session_init_mode(p, "repl"); }

/* Sends tool/execute {name, arguments} and returns the request id. `args` is
 * owned by the call. */
static int send_tool(Plugin *p, const char *name, cJSON *args) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", name);
    cJSON_AddItemToObject(params, "arguments", args != NULL ? args : cJSON_CreateObject());
    return plugin_send_request(p, "tool/execute", params);
}

/* The reply's `result.success`; returns its `result.result` (the text the
 * model receives, living in `reply`). */
static const char *tool_reply_text(cJSON *reply, int *success) {
    cJSON *res = cJSON_GetObjectItem(reply, "result");
    TEST_ASSERT_NOT_NULL_MESSAGE(res, "tool reply has no result object");
    *success = bool_at(res, "success");
    return str_at(res, "result");
}

/* Sends a tool call and waits for its reply within `timeout_ms`; returns the
 * parsed reply (caller frees) and sets `*elapsed_ms` when non-NULL. */
static cJSON *tool_call(Plugin *p, const char *name, cJSON *args, int timeout_ms, long *elapsed_ms) {
    const long t0 = now_ms();
    const int id = send_tool(p, name, args);
    char *raw = wait_line_id(p, id, timeout_ms);
    const long elapsed = now_ms() - t0;
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "tool call did not reply in time");
    if (elapsed_ms != NULL) *elapsed_ms = elapsed;
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(reply);
    return reply;
}

static cJSON *chart_args(int snapshot, const char *title) {
    cJSON *args = cJSON_CreateObject();
    cJSON *spec = cJSON_AddObjectToObject(args, "spec");
    if (spec != NULL) {
        cJSON *series = cJSON_AddArrayToObject(spec, "series");
        if (series != NULL) {
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "type", "bar");
            cJSON_AddItemToArray(series, item);
        }
    }
    if (title != NULL) cJSON_AddStringToObject(args, "title", title);
    if (snapshot) cJSON_AddBoolToObject(args, "snapshot", 1);
    return args;
}

/* `media/ready` with the given `caps.graphics` ("kitty" or "none"). */
static cJSON *make_ready_graphics(const char *view, int cols, int rows, int term_cols, int term_rows, int cw, int ch,
                                  const char *graphics) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "view", view);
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
    cJSON_AddStringToObject(caps, "graphics", graphics);
    cJSON_AddBoolToObject(caps, "remote", 0);
    cJSON_AddBoolToObject(caps, "shm", 0);
    cJSON_AddBoolToObject(caps, "raw", 0);
    cJSON_AddBoolToObject(caps, "png", strcmp(graphics, "kitty") == 0);
    return params;
}

static cJSON *make_ready(const char *view, int cols, int rows, int term_cols, int term_rows, int cw, int ch) {
    return make_ready_graphics(view, cols, rows, term_cols, term_rows, cw, ch, "kitty");
}

/* The same, with the `caps.remote: true` core computes for an SSH or tmux
 * session (`SSH_CONNECTION`/`SSH_TTY`/`TMUX`); the transport caps are
 * identical because PNG is the only transport. */
static cJSON *make_ready_remote(const char *view, int cols, int rows, int term_cols, int term_rows, int cw, int ch) {
    cJSON *params = make_ready(view, cols, rows, term_cols, term_rows, cw, ch);
    cJSON *caps = cJSON_GetObjectItem(params, "caps");
    cJSON_DeleteItemFromObject(caps, "remote");
    cJSON_AddBoolToObject(caps, "remote", 1);
    return params;
}

static cJSON *make_resize(const char *view, int cols, int rows, int term_cols, int term_rows, int cw, int ch) {
    cJSON *params = make_ready(view, cols, rows, term_cols, term_rows, cw, ch);
    cJSON_DeleteItemFromObject(params, "focused");
    cJSON_DeleteItemFromObject(params, "caps");
    return params;
}

/* A media/input notification for `view` of `kind`. */
static cJSON *input_params(const char *view, const char *kind) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "view", view);
    cJSON_AddStringToObject(params, "kind", kind);
    return params;
}

static void send_input(Plugin *p, cJSON *params) { plugin_notify(p, "media/input", params); }

/* The nth tg op `op` fake_tg logged, as a duplicate the caller frees. Waits up
 * to 3 s for it to arrive. */
static cJSON *wait_recv_op(const char *op, int nth) {
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, op, nth, 3000, &l), op);
    cJSON *found = cJSON_Duplicate(log_find_recv_op(&l, op, nth), 1);
    log_free(&l);
    TEST_ASSERT_NOT_NULL_MESSAGE(found, op);
    return found;
}

/* No media/event line was ever emitted: nothing on stdout queued and nothing
 * sent within `ms`. Core has no media/event route (D10). */
static void assert_no_media_event(Plugin *p, int ms) {
    for (int i = 0; i < p->qcount; i++) {
        TEST_ASSERT_NULL_MESSAGE(strstr(p->queue[i], "media/event"), p->queue[i]);
    }
    char *line = wait_line_method(p, "media/event", ms);
    if (line != NULL) {
        TEST_FAIL_MESSAGE(line);
    }
}

/* Starts the plugin and runs media_chart: checks the reply is immediate
 * ({"view":"chart-1","status":"open"}), the media/open it sends asks for a
 * 60x12 block, and that no tg serve child exists before media/ready. */
static void open_chart(Plugin *p) {
    plugin_start(p, 1);
    session_init(p);
    long elapsed = 0;
    cJSON *reply = tool_call(p, "media_chart", chart_args(0, NULL), 5000, &elapsed);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 1000, "an open tool call blocked");
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_EQUAL_STRING("open", str_at(res, "status"));
    TEST_ASSERT_EQUAL_STRING("![chart](media:chart-1)", str_at(res, "embed"));
    TEST_ASSERT_TRUE_MESSAGE(str_at(res, "note") != NULL && str_at(res, "note")[0] != '\0', "no embed note");
    cJSON_Delete(res);
    cJSON_Delete(reply);

    char *raw = wait_line_method(p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open");
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(open);
    cJSON *op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL(100, int_at(op, "cols"));
    TEST_ASSERT_EQUAL(30, int_at(op, "rows"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "title"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "kind"));
    cJSON_Delete(open);

    /* No tg serve child until core grants graphics in media/ready. */
    TEST_ASSERT_TRUE_MESSAGE(access(g_args_file, F_OK) != 0, "tg started before media/ready");
}

/* Drains the media/layout and media/frame a media/ready (or a tg resize)
 * produces for a `cols` x `rows` block. */
static void drain_ready(Plugin *p, const char *view, int cols, int rows) {
    char *raw = wait_line_method(p, "media/layout", 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout");
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    cJSON *lp = cJSON_GetObjectItem(layout, "params");
    TEST_ASSERT_EQUAL_STRING(view, str_at(lp, "view"));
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
    TEST_ASSERT_EQUAL_STRING(view, str_at(fp, "view"));
    TEST_ASSERT_EQUAL(1, int_at(fp, "frame"));
    TEST_ASSERT_EQUAL_STRING("png", str_at(fp, "transport"));
    assert_frame_png(fp);
    TEST_ASSERT_EQUAL(FAKE_PNG_WIDTH, int_at(fp, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_HEIGHT, int_at(fp, "height"));
    TEST_ASSERT_EQUAL(cols, int_at(fp, "cols"));
    TEST_ASSERT_EQUAL(rows, int_at(fp, "rows"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(fp, "format"), "PNG frames carry no format key");
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(fp, "shm"), "the PNG path has no shm name");
    cJSON_Delete(frame);
}

/* Sends media/ready for `view` (`cols` x `rows` block in a `term_cols` x
 * `term_rows` terminal with `cw` x `ch` px cells), and drains the
 * media/layout and media/frame it produces. */
static void grant_ready(Plugin *p, const char *view, int term_cols, int term_rows, int cw, int ch, int cols,
                        int rows) {
    plugin_notify(p, "media/ready", make_ready(view, cols, rows, term_cols, term_rows, cw, ch));
    drain_ready(p, view, cols, rows);
}

/* Runs media_chart, grants graphics and drains the layout and frame: leaves
 * the plugin running with view chart-1 open and one frame sent. */
static void begin_session(Plugin *p, int term_cols, int term_rows, int cw, int ch, int cols, int rows) {
    open_chart(p);
    grant_ready(p, "chart-1", term_cols, term_rows, cw, ch, cols, rows);
}

/* Sends `tool/execute media_chart {spec, snapshot:true}` and waits for the
 * media/open it emits; returns the tool request's id. */
static int send_snapshot_chart(Plugin *p) {
    const int id = send_tool(p, "media_chart", chart_args(1, NULL));
    char *raw = wait_line_method(p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a snapshot call");
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(open);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(cJSON_GetObjectItem(open, "params"), "view"));
    cJSON_Delete(open);
    return id;
}

/* The expected snapshot path for the first snapshot of `view`. */
static void snapshot_path(char *out, size_t len, const char *view, int request) {
    snprintf(out, len, "%s/%s-%d.png", g_snap_dir, view, request);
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

static void assert_param(cJSON *tool, int index, const char *name, const char *type, int required) {
    cJSON *params = cJSON_GetObjectItem(tool, "parameters");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsArray(params), "parameters is not an array");
    cJSON *p = cJSON_GetArrayItem(params, index);
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_STRING(name, str_at(p, "name"));
    TEST_ASSERT_EQUAL_STRING(type, str_at(p, "type"));
    TEST_ASSERT_TRUE_MESSAGE(strlen(str_at(p, "description")) > 0, name);
    TEST_ASSERT_EQUAL(required, bool_at(p, "required"));
}

/* The manifest declares the four model tools with their exact parameters and
 * no slash commands; core's `plugin_<name>_<tool>` rule turns them into
 * plugin_media_media_*. */
static void test_manifest_tools(void) {
    Plugin p;
    plugin_start(&p, 1);
    cJSON *r = initialize_reply(&p, "repl");
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_NOT_NULL(str_at(result, "description"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(result, "commands"), "media declares no slash commands");
    cJSON *tools = cJSON_GetObjectItem(result, "tools");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsArray(tools), "manifest has no tools array");
    TEST_ASSERT_EQUAL(4, cJSON_GetArraySize(tools));

    const char *core_names[] = {"plugin_media_media_chart", "plugin_media_media_web", "plugin_media_media_image",
                                "plugin_media_media_close"};
    for (int i = 0; i < 4; i++) {
        cJSON *tool = cJSON_GetArrayItem(tools, i);
        TEST_ASSERT_NOT_NULL(tool);
        char prefixed[128];
        snprintf(prefixed, sizeof(prefixed), "plugin_media_%s", str_at(tool, "name"));
        TEST_ASSERT_EQUAL_STRING(core_names[i], prefixed);
        TEST_ASSERT_TRUE_MESSAGE(strlen(str_at(tool, "description")) > 0, core_names[i]);
    }

    cJSON *chart = cJSON_GetArrayItem(tools, 0);
    TEST_ASSERT_EQUAL_STRING("media_chart", str_at(chart, "name"));
    TEST_ASSERT_EQUAL(5, cJSON_GetArraySize(cJSON_GetObjectItem(chart, "parameters")));
    assert_param(chart, 0, "spec", "object", 1);
    assert_param(chart, 1, "title", "string", 0);
    assert_param(chart, 2, "snapshot", "boolean", 0);
    assert_param(chart, 3, "width", "integer", 0);
    assert_param(chart, 4, "height", "integer", 0);

    cJSON *web = cJSON_GetArrayItem(tools, 1);
    TEST_ASSERT_EQUAL_STRING("media_web", str_at(web, "name"));
    TEST_ASSERT_EQUAL(5, cJSON_GetArraySize(cJSON_GetObjectItem(web, "parameters")));
    assert_param(web, 0, "url", "string", 1);
    assert_param(web, 1, "title", "string", 0);
    assert_param(web, 2, "snapshot", "boolean", 0);
    assert_param(web, 3, "width", "integer", 0);
    assert_param(web, 4, "height", "integer", 0);

    cJSON *image = cJSON_GetArrayItem(tools, 2);
    TEST_ASSERT_EQUAL_STRING("media_image", str_at(image, "name"));
    TEST_ASSERT_EQUAL(5, cJSON_GetArraySize(cJSON_GetObjectItem(image, "parameters")));
    assert_param(image, 0, "path", "string", 1);
    assert_param(image, 1, "title", "string", 0);
    assert_param(image, 2, "snapshot", "boolean", 0);
    assert_param(image, 3, "width", "integer", 0);
    assert_param(image, 4, "height", "integer", 0);

    cJSON *close = cJSON_GetArrayItem(tools, 3);
    TEST_ASSERT_EQUAL_STRING("media_close", str_at(close, "name"));
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(cJSON_GetObjectItem(close, "parameters")));
    assert_param(close, 0, "view", "string", 1);

    cJSON_Delete(r);
    plugin_shutdown(&p);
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
    cJSON *r = initialize_reply(&p, "repl");
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(result, "commands"), "media declares no slash commands");
    cJSON *tools = cJSON_GetObjectItem(result, "tools");
    TEST_ASSERT_TRUE(cJSON_IsArray(tools));
    TEST_ASSERT_EQUAL(4, cJSON_GetArraySize(tools));
    cJSON *cap = cJSON_GetObjectItem(cJSON_GetObjectItem(result, "capabilities"), "media");
    TEST_ASSERT_NOT_NULL(cap);
    TEST_ASSERT_EQUAL_STRING("missing", str_at(cap, "status"));
    /* Copy it: the string lives in the tree cJSON_Delete(r) frees. */
    char hint[512];
    snprintf(hint, sizeof(hint), "%s", str_at(cap, "hint"));
    TEST_ASSERT_EQUAL_STRING(tg_platform_hint(tg_platform_id()), hint);
    TEST_ASSERT_TRUE(strlen(hint) <= 200);
    TEST_ASSERT_NULL(strchr(hint, '\n'));
    cJSON_Delete(r);

    /* Every tool answers within the 5 s cap with the install hint. */
    char image_path[PATH_MAX + 32];
    snprintf(image_path, sizeof(image_path), "%s/picture.png", g_home);
    TEST_ASSERT_EQUAL_INT(0, write_text_file(image_path, "not really a png"));

    cJSON *image_args = cJSON_CreateObject();
    cJSON_AddStringToObject(image_args, "path", image_path);
    cJSON *web_args = cJSON_CreateObject();
    cJSON_AddStringToObject(web_args, "url", "https://example.com");
    cJSON_AddBoolToObject(web_args, "snapshot", 1);
    cJSON *close_args = cJSON_CreateObject();
    cJSON_AddStringToObject(close_args, "view", "chart-1");
    const struct {
        const char *name;
        cJSON *args;
    } calls[] = {
        {"media_chart", chart_args(0, NULL)},
        {"media_web", web_args},
        {"media_image", image_args},
        {"media_close", close_args},
    };
    for (size_t i = 0; i < sizeof(calls) / sizeof(calls[0]); i++) {
        cJSON *reply = tool_call(&p, calls[i].name, calls[i].args, 5000, NULL);
        int ok = 0;
        const char *text = tool_reply_text(reply, &ok);
        TEST_ASSERT_FALSE_MESSAGE(ok, calls[i].name);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(hint, text, calls[i].name);
        cJSON_Delete(reply);
    }
    /* With snapshot: true too. */
    cJSON *snap_reply = tool_call(&p, "media_chart", chart_args(1, NULL), 5000, NULL);
    int ok = 0;
    TEST_ASSERT_EQUAL_STRING(hint, tool_reply_text(snap_reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(snap_reply);

    plugin_shutdown(&p);
}

static void test_manifest_ready_tg(void) {
    Plugin p;
    plugin_start(&p, 1);
    cJSON *r = initialize_reply(&p, "repl");
    cJSON *cap = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "result"), "capabilities"), "media");
    TEST_ASSERT_NOT_NULL(cap);
    TEST_ASSERT_EQUAL_STRING("ready", str_at(cap, "status"));
    const cJSON *hint = cJSON_GetObjectItem(cap, "hint");
    TEST_ASSERT_TRUE(hint == NULL || (cJSON_IsString(hint) && hint->valuestring[0] == '\0'));
    cJSON_Delete(r);
    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve started without a view");
    plugin_shutdown(&p);
}

/* Bad arguments and an unknown tool answer success:false with a one-line
 * message, and nothing spawns tg. */
static void test_tool_validation_errors(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "spec", "not json");
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    int ok = 0;
    TEST_ASSERT_EQUAL_STRING("media_chart needs a JSON object or array in spec", tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    reply = tool_call(&p, "media_chart", cJSON_CreateObject(), 5000, NULL);
    TEST_ASSERT_EQUAL_STRING("media_chart needs a JSON object or array in spec", tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", "/nonexistent/scaffold-media-test.png");
    reply = tool_call(&p, "media_image", args, 5000, NULL);
    const char *err = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, strncmp(err, "no such file:", 13), err);
    cJSON_Delete(reply);

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "url", "");
    reply = tool_call(&p, "media_web", args, 5000, NULL);
    TEST_ASSERT_EQUAL_STRING("media_web needs a url", tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    reply = tool_call(&p, "media_bogus", cJSON_CreateObject(), 5000, NULL);
    TEST_ASSERT_EQUAL_STRING("unknown tool", tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve started without media/ready");
    plugin_shutdown(&p);
}

/* Two chart calls open chart-1 and chart-2 from one counter; a title argument
 * overrides the default; kind and title reach media/open and the tg open
 * carries the same spec. */
static void test_tool_open_ids_and_titles(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    long elapsed = 0;
    cJSON *reply = tool_call(&p, "media_chart", chart_args(0, NULL), 5000, &elapsed);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 1000, "media_chart blocked");
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_EQUAL_STRING("open", str_at(res, "status"));
    cJSON_Delete(res);
    cJSON_Delete(reply);

    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL(raw);
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    cJSON *op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "kind"));
    TEST_ASSERT_EQUAL_STRING("chart", str_at(op, "title"));
    TEST_ASSERT_EQUAL(100, int_at(op, "cols"));
    TEST_ASSERT_EQUAL(30, int_at(op, "rows"));
    cJSON_Delete(open);

    /* Second call: same kind, next id from the shared counter. */
    reply = tool_call(&p, "media_chart", chart_args(0, "My chart"), 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE(ok);
    res = cJSON_Parse(text);
    TEST_ASSERT_EQUAL_STRING("chart-2", str_at(res, "view"));
    TEST_ASSERT_EQUAL_STRING("open", str_at(res, "status"));
    cJSON_Delete(res);
    cJSON_Delete(reply);
    raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL(raw);
    open = cJSON_Parse(raw);
    free(raw);
    op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("chart-2", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("My chart", str_at(op, "title"));
    cJSON_Delete(open);

    /* A web and an image call take the next ids in the same sequence. */
    cJSON *web_args = cJSON_CreateObject();
    cJSON_AddStringToObject(web_args, "url", "https://example.com");
    reply = tool_call(&p, "media_web", web_args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE(ok);
    res = cJSON_Parse(text);
    TEST_ASSERT_EQUAL_STRING("web-3", str_at(res, "view"));
    cJSON_Delete(res);
    cJSON_Delete(reply);
    raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL(raw);
    open = cJSON_Parse(raw);
    free(raw);
    op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("web-3", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("web", str_at(op, "kind"));
    TEST_ASSERT_EQUAL_STRING("https://example.com", str_at(op, "title"));
    cJSON_Delete(open);

    char image_path[PATH_MAX + 32];
    snprintf(image_path, sizeof(image_path), "%s/picture.png", g_home);
    TEST_ASSERT_EQUAL_INT(0, write_text_file(image_path, "not really a png"));
    cJSON *image_args = cJSON_CreateObject();
    cJSON_AddStringToObject(image_args, "path", image_path);
    cJSON_AddStringToObject(image_args, "title", "My picture");
    reply = tool_call(&p, "media_image", image_args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE(ok);
    res = cJSON_Parse(text);
    TEST_ASSERT_EQUAL_STRING("image-4", str_at(res, "view"));
    cJSON_Delete(res);
    cJSON_Delete(reply);
    raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL(raw);
    open = cJSON_Parse(raw);
    free(raw);
    op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("image-4", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("image", str_at(op, "kind"));
    TEST_ASSERT_EQUAL_STRING("My picture", str_at(op, "title"));
    cJSON_Delete(open);

    /* Granting graphics to chart-1 opens it in tg with the chart spec. */
    grant_ready(&p, "chart-1", 100, 40, 10, 20, 40, 8);
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "fake tg never received open");
    cJSON *tg_open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(tg_open, "view"));
    cJSON *spec = cJSON_GetObjectItem(tg_open, "spec");
    TEST_ASSERT_TRUE(cJSON_IsObject(spec));
    cJSON *chart = cJSON_GetObjectItem(spec, "chart");
    TEST_ASSERT_TRUE(cJSON_IsObject(chart));
    cJSON *series = cJSON_GetObjectItem(chart, "series");
    TEST_ASSERT_TRUE(cJSON_IsArray(series));
    cJSON *first = cJSON_GetArrayItem(series, 0);
    TEST_ASSERT_EQUAL_STRING("bar", str_at(first, "type"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* A fifth live view is sent to core, which refuses it with media/close
 * {reason:"too many views"}: the plugin reports that as a notice and forgets
 * the view, so media_close on it answers success:false. */
static void test_tool_fifth_view_refused_by_core(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    for (int i = 1; i <= 5; i++) {
        cJSON *reply = tool_call(&p, "media_chart", chart_args(0, NULL), 5000, NULL);
        int ok = 0;
        const char *text = tool_reply_text(reply, &ok);
        TEST_ASSERT_TRUE_MESSAGE(ok, text);
        cJSON *res = cJSON_Parse(text);
        TEST_ASSERT_NOT_NULL(res);
        char want[32];
        snprintf(want, sizeof(want), "chart-%d", i);
        TEST_ASSERT_EQUAL_STRING(want, str_at(res, "view"));
        TEST_ASSERT_EQUAL_STRING("open", str_at(res, "status"));
        cJSON_Delete(res);
        cJSON_Delete(reply);

        char *raw = wait_line_method(&p, "media/open", 2000);
        TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open");
        cJSON *open = cJSON_Parse(raw);
        free(raw);
        TEST_ASSERT_EQUAL_STRING(want, str_at(cJSON_GetObjectItem(open, "params"), "view"));
        cJSON_Delete(open);
    }

    /* Core refuses the fifth with media/close and a reason. */
    cJSON *refused = cJSON_CreateObject();
    cJSON_AddStringToObject(refused, "view", "chart-5");
    cJSON_AddStringToObject(refused, "reason", "too many views");
    plugin_notify(&p, "media/close", refused);

    char *raw = wait_line_method(&p, "notice", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no notice for the refused view");
    cJSON *notice = cJSON_Parse(raw);
    free(raw);
    const char *note = str_at(cJSON_GetObjectItem(notice, "params"), "text");
    TEST_ASSERT_NOT_NULL(strstr(note, "too many views"));
    TEST_ASSERT_NOT_NULL(strstr(note, "chart-5"));
    cJSON_Delete(notice);

    /* The refused view is forgotten: closing it answers "no such view". */
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "chart-5");
    cJSON *reply = tool_call(&p, "media_close", args, 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL(strstr(text, "no such view"));
    cJSON_Delete(reply);

    /* The first four are still live. */
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "chart-1");
    reply = tool_call(&p, "media_close", args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON_Delete(reply);

    TEST_ASSERT_TRUE_MESSAGE(access(g_args_file, F_OK) != 0, "tg started without media/ready");
    plugin_shutdown(&p);
}

/* media_chart {spec, snapshot:true}: tg logs the snapshot op, the reply's
 * result parses as JSON with image.path, the file holds the decoded snapshot
 * PNG byte for byte, and the core predicate that makes the model see it is
 * satisfied. width/height echo the event's source dimensions, not the PNG's. */
static void test_tool_snapshot(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const long t0 = now_ms();
    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    char *raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the snapshot call did not reply within the 5 s cap");
    TEST_ASSERT_TRUE_MESSAGE(now_ms() - t0 < 5000, "snapshot reply came after the 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);

    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL_MESSAGE(res, "snapshot result is not JSON");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    cJSON *image = cJSON_GetObjectItem(res, "image");
    TEST_ASSERT_TRUE(cJSON_IsObject(image));
    const char *path = str_at(image, "path");
    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(want_path, path);
    const size_t plen = strlen(path);
    TEST_ASSERT_TRUE(plen > 4 && strcasecmp(path + plen - 4, ".png") == 0);
    /* The reply reports the PNG's own pixels (its IHDR), not the layout size
     * the snapshot event carries (FAKE_PNG_SNAPSHOT_SOURCE_WIDTH/HEIGHT). */
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_HEIGHT, int_at(res, "height"));
    /* A REPL snapshot reply carries the embed line too, like an open reply. */
    TEST_ASSERT_EQUAL_STRING("![chart](media:chart-1)", str_at(res, "embed"));
    TEST_ASSERT_TRUE_MESSAGE(str_at(res, "note") != NULL && str_at(res, "note")[0] != '\0', "no embed note");
    TEST_ASSERT_TRUE_MESSAGE(core_image_attachment_size(text) > 0, "core would not attach the result as an image");
    cJSON_Delete(res);
    cJSON_Delete(reply);

    assert_file_is_png_fixture(want_path, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(snap, "view"));
    TEST_ASSERT_EQUAL(1, int_at(snap, "request"));
    TEST_ASSERT_EQUAL(1024, int_at(snap, "width"));
    log_free(&l);

    /* fake_tg also emits a poster event after each frame; the plugin ignores
     * it (noted in the log) and the image came from the snapshot event. */
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "event poster ignored", 2000),
                             "the poster event was not ignored and logged");

    plugin_shutdown(&p);
}

/* A `png` field that is not a PNG is refused before any file is written: no
 * image.path reaches the model, and the reply says why. */
static void test_snapshot_non_png_refused(void) {
    g_fake_snapshot_non_png = 1;
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    char *raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the snapshot call did not reply");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);

    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE_MESSAGE(ok, "a non-PNG snapshot payload was accepted");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "chart-1"), text);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "not a PNG"), text);
    cJSON_Delete(reply);

    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_TRUE_MESSAGE(access(want_path, F_OK) != 0, "a non-PNG snapshot file was written");

    plugin_shutdown(&p);
}

/* With tg silent on snapshots and a frame already delivered, the call falls
 * back to the newest held frame and answers before core's 5 s cap. */
static void test_snapshot_deadline_held_frame_fallback(void) {
    g_fake_no_snapshot = 1;
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const long t0 = now_ms();
    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    char *raw = wait_line_id(&p, id, 5000);
    const long elapsed = now_ms() - t0;
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the snapshot call did not reply within the 5 s cap");
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 5000, "the deadline fallback missed core's 5 s cap");
    TEST_ASSERT_TRUE_MESSAGE(elapsed >= 3500, "the snapshot did not wait for its 4 s deadline");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);

    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    const char *path = str_at(cJSON_GetObjectItem(res, "image"), "path");
    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(want_path, path);
    TEST_ASSERT_EQUAL(FAKE_PNG_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_HEIGHT, int_at(res, "height"));
    TEST_ASSERT_TRUE(core_image_attachment_size(text) > 0);
    cJSON_Delete(res);
    cJSON_Delete(reply);

    /* The file is the held frame PNG, not a snapshot. */
    assert_file_is_png_fixture(want_path, FAKE_PNG_WIDTH, FAKE_PNG_HEIGHT);

    plugin_shutdown(&p);
}

/* With tg silent on snapshots and no frame at all, the call fails naming the
 * still-open view before the 5 s cap, and the view stays open. */
static void test_snapshot_deadline_no_frame(void) {
    g_fake_no_snapshot = 1;
    g_fake_no_frame = 1;
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const long t0 = now_ms();
    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    char *raw = wait_line_id(&p, id, 5000);
    const long elapsed = now_ms() - t0;
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the snapshot call did not reply within the 5 s cap");
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 5000, "the deadline reply missed core's 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);

    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "chart-1"), text);
    TEST_ASSERT_NOT_NULL(strstr(text, "still open"));
    cJSON_Delete(reply);

    /* The view is still open: the model can close it. */
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "chart-1");
    reply = tool_call(&p, "media_close", args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_TRUE(bool_at(res, "closed"));
    cJSON_Delete(res);
    cJSON_Delete(reply);

    plugin_shutdown(&p);
}

/* media_close: tg close, core media/close {reason:"closed by the model"},
 * the reply, then success:false for a second close and an unknown id; the
 * snapshot file from an earlier call is still on disk. */
static void test_tool_close(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    /* Snapshot first so there is a file to check survives the close. */
    const int sid = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    char *raw = wait_line_id(&p, sid, 5000);
    TEST_ASSERT_NOT_NULL(raw);
    cJSON *sreply = cJSON_Parse(raw);
    free(raw);
    int ok = 0;
    const char *stext = tool_reply_text(sreply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, stext);
    cJSON *sres = cJSON_Parse(stext);
    char snap_file[PATH_MAX * 2];
    snapshot_path(snap_file, sizeof(snap_file), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(snap_file, str_at(cJSON_GetObjectItem(sres, "image"), "path"));
    cJSON_Delete(sres);
    cJSON_Delete(sreply);

    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "chart-1");
    cJSON *reply = tool_call(&p, "media_close", args, 5000, NULL);
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_TRUE(bool_at(res, "closed"));
    cJSON_Delete(res);
    cJSON_Delete(reply);

    /* Core gets media/close with the model's reason. */
    raw = wait_line_method(&p, "media/close", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no core media/close");
    cJSON *cl = cJSON_Parse(raw);
    free(raw);
    cJSON *cp = cJSON_GetObjectItem(cl, "params");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(cp, "view"));
    TEST_ASSERT_EQUAL_STRING("closed by the model", str_at(cp, "reason"));
    cJSON_Delete(cl);

    /* tg got its close op. */
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l), "no tg close");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(log_find_recv_op(&l, "close", 0), "view"));
    log_free(&l);

    /* A second close and an unknown id fail. */
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "chart-1");
    reply = tool_call(&p, "media_close", args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL(strstr(text, "no such view"));
    cJSON_Delete(reply);

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "view", "web-99");
    reply = tool_call(&p, "media_close", args, 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL(strstr(text, "no such view"));
    cJSON_Delete(reply);

    /* Closing does not delete snapshot files. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, access(snap_file, R_OK), "the snapshot file was deleted on close");

    plugin_shutdown(&p);
}

/* A snapshot file with a 15-day-old mtime is removed by the plugin's own
 * start-up prune; a fresh one is kept. */
static void test_snapshot_prune_at_start(void) {
    char cache[PATH_MAX + 32];
    snprintf(cache, sizeof(cache), "%s/cache", g_scaffold_home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(cache, 0755));
    TEST_ASSERT_EQUAL_INT(0, mkdir(g_snap_dir, 0755));

    char old_file[PATH_MAX * 2], fresh_file[PATH_MAX * 2];
    snprintf(old_file, sizeof(old_file), "%s/old-1.png", g_snap_dir);
    snprintf(fresh_file, sizeof(fresh_file), "%s/fresh-1.png", g_snap_dir);
    TEST_ASSERT_EQUAL_INT(0, write_text_file(old_file, "old"));
    TEST_ASSERT_EQUAL_INT(0, write_text_file(fresh_file, "fresh"));
    const time_t now = time(NULL);
    const struct timespec times[2] = {{now - 15 * 86400, 0}, {now - 15 * 86400, 0}};
    TEST_ASSERT_EQUAL_INT(0, utimensat(AT_FDCWD, old_file, times, 0));

    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    TEST_ASSERT_TRUE_MESSAGE(access(old_file, F_OK) != 0, "the 15-day-old snapshot was not pruned at start");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, access(fresh_file, F_OK), "the fresh snapshot was pruned");
    plugin_shutdown(&p);
}

/* Headless (initialize.mode "oneshot"): a snapshot:true call sends no
 * media/open, spawns tg on the fixed headless pty, opens the view at 100x30,
 * sends no ack, closes the tg view after the snapshot and returns the image. */
static void test_headless_oneshot_snapshot(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init_mode(&p, "oneshot");

    long elapsed = 0;
    cJSON *reply = tool_call(&p, "media_chart", chart_args(1, NULL), 5000, &elapsed);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 5000, "the headless snapshot missed the 5 s cap");
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    const char *path = str_at(cJSON_GetObjectItem(res, "image"), "path");
    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(want_path, path);
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_HEIGHT, int_at(res, "height"));
    /* No transcript block headless, so no embed line to put in a reply. */
    TEST_ASSERT_NULL(cJSON_GetObjectItem(res, "embed"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(res, "note"));
    TEST_ASSERT_TRUE(core_image_attachment_size(text) > 0);
    cJSON_Delete(res);
    cJSON_Delete(reply);
    assert_file_is_png_fixture(want_path, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);

    /* Headless sends no media/open at all. */
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/open", 200), "a headless call sent media/open");

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *ws = log_find_winsize(&l, "start", 0);
    TEST_ASSERT_NOT_NULL(ws);
    TEST_ASSERT_EQUAL(100, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(40, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1200, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(920, int_at(ws, "ypixel"));
    cJSON *hello_entry = log_find_type(&l, "hello", 0);
    TEST_ASSERT_NOT_NULL(hello_entry);
    cJSON *hello = cJSON_GetObjectItem(hello_entry, "event");
    cJSON *cell = cJSON_GetObjectItem(hello, "cell");
    TEST_ASSERT_EQUAL(12, int_at(cell, "width"));
    TEST_ASSERT_EQUAL(23, int_at(cell, "height"));
    TEST_ASSERT_EQUAL(2, int_at(hello, "ratio"));

    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(open);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(100, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(30, int_at(open, "rows"));

    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(snap, "view"));
    TEST_ASSERT_EQUAL(1, int_at(snap, "request"));
    TEST_ASSERT_EQUAL(1024, int_at(snap, "width"));

    /* Headless ignores frames and credits: no ack op is ever sent, and the
     * tg view is closed after the snapshot. */
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l), "no tg close");
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "ack", 0), "a headless view sent an ack");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(log_find_recv_op(&l, "close", 0), "view"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* Headless without snapshot: refused with the interactive-REPL message and no
 * tg serve spawned. */
static void test_headless_without_snapshot_refused(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init_mode(&p, "json");

    cJSON *web_args = cJSON_CreateObject();
    cJSON_AddStringToObject(web_args, "url", "https://example.com");
    cJSON *reply = tool_call(&p, "media_web", web_args, 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "views need the interactive REPL; pass snapshot: true to render a PNG"),
                                 text);
    cJSON_Delete(reply);

    reply = tool_call(&p, "media_chart", chart_args(0, NULL), 5000, NULL);
    text = tool_reply_text(reply, &ok);
    TEST_ASSERT_FALSE(ok);
    TEST_ASSERT_NOT_NULL(strstr(text, "interactive REPL"));
    cJSON_Delete(reply);

    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve was spawned without snapshot: true");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/open", 200), "a refused headless call sent media/open");
    plugin_shutdown(&p);
}

/* A graphics:none sink (the interactive plain sink) with a live view: no tg
 * serve is spawned and no layout or frame is sent, so the block stays a text
 * fallback. */
static void test_plain_sink_view_no_tg(void) {
    Plugin p;
    open_chart(&p);
    plugin_notify(&p, "media/ready", make_ready_graphics("chart-1", 40, 8, 100, 40, 10, 20, "none"));

    TEST_ASSERT_TRUE_MESSAGE(access(g_args_file, F_OK) != 0, "a graphics:none live view spawned tg serve");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/layout", 300), "a graphics:none view sent a layout");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/frame", 300), "a graphics:none view sent a frame");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/close", 300), "a graphics:none view was closed");
    plugin_shutdown(&p);
}

/* A graphics:none sink with `snapshot: true`: tg is spawned to render the PNG
 * with its activity hidden, the image comes back, and nothing else reaches
 * core (no layout, no frame, no ack, no close). */
static void test_plain_sink_snapshot(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready_graphics("chart-1", 40, 8, 100, 40, 10, 20, "none"));
    char *raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the plain-sink snapshot did not reply");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);

    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    const char *path = str_at(cJSON_GetObjectItem(res, "image"), "path");
    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(want_path, path);
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_HEIGHT, int_at(res, "height"));
    cJSON_Delete(res);
    cJSON_Delete(reply);
    assert_file_is_png_fixture(want_path, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);

    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/layout", 300), "a plain-sink snapshot sent a layout");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/frame", 300), "a plain-sink snapshot sent a frame");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/close", 300), "a plain-sink snapshot closed the view");

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "tg never received the plain-sink open");
    TEST_ASSERT_EQUAL_STRING("hidden", str_at(log_find_recv_op(&l, "open", 0), "activity"));
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "ack", 0), "a plain-sink view was acked");
    log_free(&l);
    plugin_shutdown(&p);
}

/* A graphics:none sink still runs tg for a snapshot:true view, but input for
 * that view is never forwarded: the block is a text fallback with no page
 * interaction. */
static void test_plain_sink_input_dropped(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const int id = send_snapshot_chart(&p);
    plugin_notify(&p, "media/ready", make_ready_graphics("chart-1", 40, 8, 100, 40, 10, 20, "none"));
    char *raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the plain-sink snapshot did not reply");
    free(raw);

    cJSON *params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "press");
    cJSON_AddNumberToObject(params, "x", 1.5);
    cJSON_AddNumberToObject(params, "y", 1.5);
    send_input(&p, params);
    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 1.5);
    cJSON_AddNumberToObject(params, "y", 1.5);
    cJSON_AddNumberToObject(params, "dy", 1);
    send_input(&p, params);
    params = input_params("chart-1", "key");
    cJSON_AddStringToObject(params, "key", "a");
    send_input(&p, params);
    params = input_params("chart-1", "focus");
    cJSON_AddBoolToObject(params, "focused", 1);
    send_input(&p, params);
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "https://example.test/");
    send_input(&p, params);

    /* media/close is the marker: the plugin sends tg close, and tg reads its
     * ops in order, so any forwarded input would be logged before it. */
    cJSON *close = cJSON_CreateObject();
    cJSON_AddStringToObject(close, "view", "chart-1");
    plugin_notify(&p, "media/close", close);
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l),
                             "the plain-sink view sent tg no close");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "pointer"), "input reached tg for a graphics:none view");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "wheel"), "a wheel reached tg for a graphics:none view");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "key"), "a key reached tg for a graphics:none view");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "focus"), "a focus reached tg for a graphics:none view");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "navigate"), "a navigate reached tg for a graphics:none view");
    log_free(&l);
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
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(40, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(8, int_at(open, "rows"));
    TEST_ASSERT_EQUAL_STRING("visible", str_at(open, "activity"));
    cJSON *spec = cJSON_GetObjectItem(open, "spec");
    TEST_ASSERT_TRUE(cJSON_IsObject(spec));
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(spec, "chart"));
    log_free(&l);

    /* ack echoes frame number and both flags (not swapped). */
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "view", "chart-1");
    cJSON_AddNumberToObject(ack, "frame", 3);
    cJSON_AddBoolToObject(ack, "shown", 1);
    cJSON_AddBoolToObject(ack, "credit", 0);
    plugin_notify(&p, "media/ack", ack);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "ack", 0, 3000, &l), "no ack");
    cJSON *a = log_find_recv_op(&l, "ack", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(a, "view"));
    TEST_ASSERT_EQUAL(3, int_at(a, "frame"));
    TEST_ASSERT_TRUE(bool_at(a, "shown"));
    TEST_ASSERT_FALSE(bool_at(a, "credit"));
    log_free(&l);

    ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "view", "chart-1");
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
    plugin_notify(&p, "media/resize", make_resize("chart-1", 30, 6, 100, 40, 10, 20));
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "resize", 0, 3000, &l),
                             "no tg resize for the block budget");
    cJSON *rz = log_find_recv_op(&l, "resize", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(rz, "view"));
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
    plugin_notify(&p, "media/resize", make_resize("chart-1", 50, 12, 120, 36, 12, 23));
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

    /* Limits: core starts the plugin with the capped soft limits and the
     * inherited hard ones; the plugin raised its own soft limits to those hard
     * ones before spawning fake_tg, which inherited them. (Unlimited in the
     * devcontainer, so the soft ones are only unlimited because the plugin
     * raised them; a runner that caps the hard limits gives soft == hard.) */
    log_load(&l, g_tg_log);
    cJSON *lim = log_find_type(&l, "limits", 0);
    TEST_ASSERT_NOT_NULL(lim);
    TEST_ASSERT_EQUAL_INT64(g_hard_cpu, ll_at(lim, "cpu_hard"));
    TEST_ASSERT_EQUAL_INT64(g_hard_cpu, ll_at(lim, "cpu_soft"));
    TEST_ASSERT_EQUAL_INT64(g_hard_as, ll_at(lim, "as_hard"));
    TEST_ASSERT_EQUAL_INT64(g_hard_as, ll_at(lim, "as_soft"));
    TEST_ASSERT_EQUAL_INT64(g_hard_fsize, ll_at(lim, "fsize_hard"));
    TEST_ASSERT_EQUAL_INT64(g_hard_fsize, ll_at(lim, "fsize_soft"));
    log_free(&l);

    /* Closing the block sends tg close. */
    cJSON *close_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(close_msg, "view", "chart-1");
    plugin_notify(&p, "media/close", close_msg);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l), "no tg close");
    cJSON *cl = log_find_recv_op(&l, "close", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(cl, "view"));
    log_free(&l);

    /* Shutdown kills and reaps the fake tg child. */
    const pid_t fake_pid = g_fake_pid;
    plugin_shutdown(&p);
    TEST_ASSERT_TRUE_MESSAGE(pid_gone(fake_pid, 3000), "fake tg outlived the plugin");
    g_fake_pid = 0;
}

/* Phase 5b: the plugin half of live views, over a `media/ready` with
 * `caps.remote: true` (what core computes for an SSH or tmux session; the
 * plugin treats it as informational, the transport is the same PNG path: one
 * `frames {as:"png", limit:2097152}` before the first `open`, no shm name
 * anywhere). This test injects the core notifications itself, so it shows
 * what the plugin forwards, not what core decides to send: media/activity
 * becomes tg's `activity` with its exact field names, media/credit becomes
 * tg's `credit` and media/refresh becomes tg's `refresh`. While the view is
 * hidden the test sends no ack or credit (core sends none then either) and
 * the plugin invents none; a later visible is forwarded, and tg's refresh
 * republishes the same frame number, which the plugin forwards again (no
 * dedupe on frame reuse). A terminal resize sets the fake pty's winsize and
 * sends tg `resize`; tg's `cell` event is logged. An ack without a `frame`
 * field echoes the view's last frame number verbatim. */
static void test_fake_tg_live_ops(void) {
    Plugin p;
    open_chart(&p);
    plugin_notify(&p, "media/ready", make_ready_remote("chart-1", 40, 8, 100, 40, 10, 20));
    drain_ready(&p, "chart-1", 40, 8);

    /* Remote transport is identical: one frames {as:"png"} before the open. */
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "fake tg never received open");
    int frames_idx = -1, open_idx = -1;
    for (int i = 0; i < l.count; i++) {
        const cJSON *t = cJSON_GetObjectItem(l.items[i], "type");
        if (!cJSON_IsString(t) || strcmp(t->valuestring, "recv") != 0) continue;
        const char *op = str_at(cJSON_GetObjectItem(l.items[i], "parsed"), "op");
        if (strcmp(op, "frames") == 0 && frames_idx < 0) frames_idx = i;
        if (strcmp(op, "open") == 0 && open_idx < 0) open_idx = i;
    }
    TEST_ASSERT_EQUAL(1, log_count_recv_op(&l, "frames"));
    TEST_ASSERT_TRUE_MESSAGE(frames_idx >= 0 && frames_idx < open_idx, "frames did not precede open");
    cJSON *frames = log_find_recv_op(&l, "frames", 0);
    TEST_ASSERT_EQUAL_STRING("png", str_at(frames, "as"));
    TEST_ASSERT_EQUAL(2097152, int_at(frames, "limit"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(frames, "shm"));
    log_free(&l);

    /* media/activity hidden reaches tg with exactly op, view and activity. */
    cJSON *act = cJSON_CreateObject();
    cJSON_AddStringToObject(act, "view", "chart-1");
    cJSON_AddStringToObject(act, "activity", "hidden");
    plugin_notify(&p, "media/activity", act);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "activity", 0, 3000, &l),
                             "no tg activity op");
    cJSON *a = log_find_recv_op(&l, "activity", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(a, "view"));
    TEST_ASSERT_EQUAL_STRING("hidden", str_at(a, "activity"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, cJSON_GetArraySize(a), "activity op has extra fields");
    log_free(&l);

    /* No ack or credit was sent for the hidden view, so none may reach tg:
     * the plugin sends only what it is told. */
    usleep(200000);
    log_load(&l, g_tg_log);
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "ack", 0), "an ack reached tg while hidden");
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "credit", 0), "a credit reached tg while hidden");
    log_free(&l);

    /* An activity value tg does not know is dropped rather than forwarded
     * (tg would refuse the whole request). */
    act = cJSON_CreateObject();
    cJSON_AddStringToObject(act, "view", "chart-1");
    cJSON_AddStringToObject(act, "activity", "bogus");
    plugin_notify(&p, "media/activity", act);
    usleep(200000);
    log_load(&l, g_tg_log);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "activity"), "an unknown activity was forwarded");
    log_free(&l);

    /* Back in view: activity visible, tg `credit` (op + view only) and tg
     * `refresh`. */
    act = cJSON_CreateObject();
    cJSON_AddStringToObject(act, "view", "chart-1");
    cJSON_AddStringToObject(act, "activity", "visible");
    plugin_notify(&p, "media/activity", act);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "activity", 1, 3000, &l),
                             "no second tg activity op");
    a = log_find_recv_op(&l, "activity", 1);
    TEST_ASSERT_EQUAL_STRING("visible", str_at(a, "activity"));
    log_free(&l);

    cJSON *credit = cJSON_CreateObject();
    cJSON_AddStringToObject(credit, "view", "chart-1");
    plugin_notify(&p, "media/credit", credit);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "credit", 0, 3000, &l),
                             "no tg credit op");
    cJSON *cr = log_find_recv_op(&l, "credit", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(cr, "view"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, cJSON_GetArraySize(cr), "credit op has extra fields");
    log_free(&l);

    cJSON *refresh = cJSON_CreateObject();
    cJSON_AddStringToObject(refresh, "view", "chart-1");
    plugin_notify(&p, "media/refresh", refresh);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "refresh", 0, 3000, &l),
                             "no tg refresh op");
    cJSON *rf = log_find_recv_op(&l, "refresh", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(rf, "view"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, cJSON_GetArraySize(rf), "refresh op has extra fields");
    log_free(&l);

    /* fake_tg republishes frame 1 on refresh; the plugin forwards it again
     * rather than dropping the reused frame number. */
    char *raw = wait_line_method(&p, "media/frame", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "refresh did not republish the frame");
    cJSON *frame = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(frame);
    cJSON *fp = cJSON_GetObjectItem(frame, "params");
    TEST_ASSERT_EQUAL(1, int_at(fp, "frame"));
    TEST_ASSERT_EQUAL_STRING("png", str_at(fp, "transport"));
    assert_frame_png(fp);
    cJSON_Delete(frame);

    /* An ack without a `frame` field echoes the view's last frame number
     * verbatim (1, the frame just forwarded). */
    cJSON *ack = cJSON_CreateObject();
    cJSON_AddStringToObject(ack, "view", "chart-1");
    cJSON_AddBoolToObject(ack, "shown", 1);
    cJSON_AddBoolToObject(ack, "credit", 0);
    plugin_notify(&p, "media/ack", ack);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "ack", 0, 3000, &l), "no tg ack");
    cJSON *ak = log_find_recv_op(&l, "ack", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(ak, "view"));
    TEST_ASSERT_EQUAL(1, int_at(ak, "frame"));
    TEST_ASSERT_TRUE(bool_at(ak, "shown"));
    TEST_ASSERT_FALSE(bool_at(ak, "credit"));
    log_free(&l);

    /* A terminal resize (as on resume) sets the pty winsize, sends tg resize,
     * notes tg's `cell` event in tg-serve.log and forwards its layout. */
    plugin_notify(&p, "media/resize", make_resize("chart-1", 30, 6, 120, 36, 12, 23));
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "resize", 0, 3000, &l),
                             "no tg resize op");
    cJSON *rz = log_find_recv_op(&l, "resize", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(rz, "view"));
    TEST_ASSERT_EQUAL(30, int_at(rz, "cols"));
    TEST_ASSERT_EQUAL(6, int_at(rz, "rows"));
    log_free(&l);
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_winsize, "resize", 0, 3000, &l),
                             "the fake pty's winsize did not change");
    cJSON *ws = log_find_winsize(&l, "resize", 0);
    TEST_ASSERT_EQUAL(120, int_at(ws, "cols"));
    TEST_ASSERT_EQUAL(36, int_at(ws, "rows"));
    TEST_ASSERT_EQUAL(1440, int_at(ws, "xpixel"));
    TEST_ASSERT_EQUAL(828, int_at(ws, "ypixel"));
    log_free(&l);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "tg cell 12x23 px ratio 2.00", 3000),
                             "tg's cell event was not noted in tg-serve.log");
    raw = wait_line_method(&p, "media/layout", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout after the tg cell change");
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL(30, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    TEST_ASSERT_EQUAL(6, int_at(cJSON_GetObjectItem(layout, "params"), "rows"));
    cJSON_Delete(layout);

    /* No op sent to tg ever names a shm object: no `shm` substring in any
     * received line, remote or local. */
    log_load(&l, g_tg_log);
    for (int i = 0; i < l.count; i++) {
        const cJSON *rawf = cJSON_GetObjectItem(l.items[i], "raw");
        if (cJSON_IsString(rawf) && rawf->valuestring != NULL) {
            TEST_ASSERT_NULL_MESSAGE(strstr(rawf->valuestring, "shm"), rawf->valuestring);
        }
    }
    log_free(&l);

    plugin_shutdown(&p);
}

/* Phase 5b: media/activity can arrive before tg has said hello. Core sends
 * media/ready then media/activity in the same pump, so a view that opens
 * off-screen (or less than half in view) sends its `hidden` activity while tg
 * is still starting and the view's `open` has not gone out. fake_tg delays its
 * hello for this test; the plugin keeps the activity and the `open` it sends
 * once tg is ready carries it, so tg never runs the view at the visible rate. */
static void test_fake_tg_activity_before_open(void) {
    g_fake_hello_delay_ms = 700;
    Plugin p;
    open_chart(&p);
    /* media/ready spawns tg (which sleeps before hello) and cannot send the
     * open yet; the activity that follows at once must not be lost. */
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    cJSON *act = cJSON_CreateObject();
    cJSON_AddStringToObject(act, "view", "chart-1");
    cJSON_AddStringToObject(act, "activity", "hidden");
    plugin_notify(&p, "media/activity", act);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 5000, &l),
                             "fake tg never received open");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("hidden", str_at(open, "activity"),
                                     "the open did not carry the activity sent before tg's hello");
    /* The open carried it, so no separate activity op was needed. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "activity"),
                                  "an activity op duplicated the open's activity");
    log_free(&l);
    plugin_shutdown(&p);
}


/* Phase 6b: core's media/input notifications become tg's input ops with the
 * exact field names tg parses (focus.focused, navigate.url, zoom.level,
 * pointer.kind/x/y/button, wheel.dx/dy with the verified sign, history.delta,
 * dialog.accept/text, menu.item). One notch is one cell and positive dy
 * scrolls down: WheelUp (dy -1) and WheelDown (dy +1) pass through unchanged,
 * and a wheel with `shift` set is inverted by the plugin (tg serve passes
 * shift through without inverting): Shift+WheelUp arrives at tg as dy +1 with
 * shift still true. zoom.level is clamped to tg's 0.3..5.0 before sending.
 * Unknown kinds, missing or wrong-typed fields and inputs for an unknown view
 * are ignored, never sent to tg. */
static void test_fake_tg_input_ops(void) {
    Plugin p;
    begin_session(&p, 100, 40, 10, 20, 40, 8);

    cJSON *params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "press");
    cJSON_AddStringToObject(params, "button", "left");
    cJSON_AddNumberToObject(params, "x", 2.5);
    cJSON_AddNumberToObject(params, "y", 1.5);
    cJSON_AddBoolToObject(params, "ctrl", 1);
    send_input(&p, params);
    cJSON *op = wait_recv_op("pointer", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("press", str_at(op, "kind"));
    TEST_ASSERT_EQUAL_STRING("left", str_at(op, "button"));
    assert_number_at(op, "x", 2.5);
    assert_number_at(op, "y", 1.5);
    TEST_ASSERT_TRUE(bool_at(op, "ctrl"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(op, "shift"));
    TEST_ASSERT_EQUAL_INT_MESSAGE(7, cJSON_GetArraySize(op), "pointer press fields");
    cJSON_Delete(op);

    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "move");
    cJSON_AddNumberToObject(params, "x", 3.5);
    cJSON_AddNumberToObject(params, "y", 4.5);
    send_input(&p, params);
    op = wait_recv_op("pointer", 1);
    TEST_ASSERT_EQUAL_STRING("move", str_at(op, "kind"));
    assert_number_at(op, "x", 3.5);
    assert_number_at(op, "y", 4.5);
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(op, "button"), "move carries no button");
    TEST_ASSERT_EQUAL_INT(5, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "release");
    cJSON_AddStringToObject(params, "button", "right");
    cJSON_AddNumberToObject(params, "x", 0.5);
    cJSON_AddNumberToObject(params, "y", 0.5);
    cJSON_AddBoolToObject(params, "shift", 1);
    cJSON_AddBoolToObject(params, "alt", 1);
    cJSON_AddBoolToObject(params, "meta", 1);
    send_input(&p, params);
    op = wait_recv_op("pointer", 2);
    TEST_ASSERT_EQUAL_STRING("release", str_at(op, "kind"));
    TEST_ASSERT_EQUAL_STRING("right", str_at(op, "button"));
    TEST_ASSERT_TRUE(bool_at(op, "shift"));
    TEST_ASSERT_TRUE(bool_at(op, "alt"));
    TEST_ASSERT_TRUE(bool_at(op, "meta"));
    TEST_ASSERT_EQUAL_INT(9, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "leave");
    cJSON_AddNumberToObject(params, "x", 1.5);
    cJSON_AddNumberToObject(params, "y", 2.5);
    send_input(&p, params);
    op = wait_recv_op("pointer", 3);
    TEST_ASSERT_EQUAL_STRING("leave", str_at(op, "kind"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(op, "button"));
    TEST_ASSERT_EQUAL_INT(5, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* WheelUp: dy -1. WheelDown: dy +1. */
    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 5.5);
    cJSON_AddNumberToObject(params, "y", 2.5);
    cJSON_AddNumberToObject(params, "dx", 0);
    cJSON_AddNumberToObject(params, "dy", -1);
    send_input(&p, params);
    op = wait_recv_op("wheel", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    assert_number_at(op, "x", 5.5);
    assert_number_at(op, "y", 2.5);
    assert_number_at(op, "dx", 0.0);
    assert_number_at(op, "dy", -1.0);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(op, "shift"));
    TEST_ASSERT_EQUAL_INT(6, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 5.5);
    cJSON_AddNumberToObject(params, "y", 2.5);
    cJSON_AddNumberToObject(params, "dx", 0);
    cJSON_AddNumberToObject(params, "dy", 1);
    send_input(&p, params);
    op = wait_recv_op("wheel", 1);
    assert_number_at(op, "dy", 1.0);
    cJSON_Delete(op);

    /* Shift+WheelUp: shift passes through and the plugin inverts dy to +1. */
    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 5.5);
    cJSON_AddNumberToObject(params, "y", 2.5);
    cJSON_AddNumberToObject(params, "dx", 0);
    cJSON_AddNumberToObject(params, "dy", -1);
    cJSON_AddBoolToObject(params, "shift", 1);
    send_input(&p, params);
    op = wait_recv_op("wheel", 2);
    assert_number_at(op, "dy", 1.0);
    TEST_ASSERT_TRUE(bool_at(op, "shift"));
    TEST_ASSERT_EQUAL_INT(7, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* Shift+WheelDown: inverted to dy -1. Alt/ctrl/meta pass through. */
    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 5.5);
    cJSON_AddNumberToObject(params, "y", 2.5);
    cJSON_AddNumberToObject(params, "dx", 0);
    cJSON_AddNumberToObject(params, "dy", 1);
    cJSON_AddBoolToObject(params, "shift", 1);
    cJSON_AddBoolToObject(params, "alt", 1);
    cJSON_AddBoolToObject(params, "ctrl", 1);
    cJSON_AddBoolToObject(params, "meta", 1);
    send_input(&p, params);
    op = wait_recv_op("wheel", 3);
    assert_number_at(op, "dy", -1.0);
    TEST_ASSERT_TRUE(bool_at(op, "shift"));
    TEST_ASSERT_TRUE(bool_at(op, "alt"));
    TEST_ASSERT_TRUE(bool_at(op, "ctrl"));
    TEST_ASSERT_TRUE(bool_at(op, "meta"));
    TEST_ASSERT_EQUAL_INT(10, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* Named key with a modifier, then a single character. */
    params = input_params("chart-1", "key");
    cJSON_AddStringToObject(params, "key", "pagedown");
    cJSON_AddBoolToObject(params, "shift", 1);
    send_input(&p, params);
    op = wait_recv_op("key", 0);
    TEST_ASSERT_EQUAL_STRING("pagedown", str_at(op, "key"));
    TEST_ASSERT_TRUE(bool_at(op, "shift"));
    TEST_ASSERT_EQUAL_INT(4, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "key");
    cJSON_AddStringToObject(params, "key", "a");
    cJSON_AddBoolToObject(params, "ctrl", 1);
    send_input(&p, params);
    op = wait_recv_op("key", 1);
    TEST_ASSERT_EQUAL_STRING("a", str_at(op, "key"));
    TEST_ASSERT_TRUE(bool_at(op, "ctrl"));
    cJSON_Delete(op);

    /* Pasted text. */
    params = input_params("chart-1", "text");
    cJSON_AddStringToObject(params, "text", "hello world");
    send_input(&p, params);
    op = wait_recv_op("text", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL_STRING("hello world", str_at(op, "text"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* focus uses the field name `focused`, not `focus`. */
    params = input_params("chart-1", "focus");
    cJSON_AddBoolToObject(params, "focused", 1);
    send_input(&p, params);
    op = wait_recv_op("focus", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_TRUE(bool_at(op, "focused"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(op, "focus"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "focus");
    cJSON_AddBoolToObject(params, "focused", 0);
    send_input(&p, params);
    op = wait_recv_op("focus", 1);
    TEST_ASSERT_FALSE(bool_at(op, "focused"));
    cJSON_Delete(op);

    /* navigate uses `url`; history uses `delta`. */
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "https://example.test/page");
    send_input(&p, params);
    op = wait_recv_op("navigate", 0);
    TEST_ASSERT_EQUAL_STRING("https://example.test/page", str_at(op, "url"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "history");
    cJSON_AddNumberToObject(params, "delta", -2);
    send_input(&p, params);
    op = wait_recv_op("history", 0);
    TEST_ASSERT_EQUAL_INT(-2, int_at(op, "delta"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    send_input(&p, input_params("chart-1", "reload"));
    op = wait_recv_op("reload", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    send_input(&p, input_params("chart-1", "stop"));
    op = wait_recv_op("stop", 0);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* zoom: in range passes through; out of range is clamped to 0.3..5.0. */
    params = input_params("chart-1", "zoom");
    cJSON_AddNumberToObject(params, "level", 2.0);
    send_input(&p, params);
    op = wait_recv_op("zoom", 0);
    assert_number_at(op, "level", 2.0);
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "zoom");
    cJSON_AddNumberToObject(params, "level", 9);
    send_input(&p, params);
    op = wait_recv_op("zoom", 1);
    assert_number_at(op, "level", 5.0);
    cJSON_Delete(op);

    params = input_params("chart-1", "zoom");
    cJSON_AddNumberToObject(params, "level", 0.1);
    send_input(&p, params);
    op = wait_recv_op("zoom", 2);
    assert_number_at(op, "level", 0.3);
    cJSON_Delete(op);

    params = input_params("chart-1", "zoom");
    cJSON_AddNumberToObject(params, "level", -2);
    send_input(&p, params);
    op = wait_recv_op("zoom", 3);
    assert_number_at(op, "level", 0.3);
    cJSON_Delete(op);

    /* dialog: accept travels with its text; a cancel never carries text. */
    params = input_params("chart-1", "dialog");
    cJSON_AddBoolToObject(params, "accept", 1);
    cJSON_AddStringToObject(params, "text", "OK");
    send_input(&p, params);
    op = wait_recv_op("dialog", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_TRUE(bool_at(op, "accept"));
    TEST_ASSERT_EQUAL_STRING("OK", str_at(op, "text"));
    TEST_ASSERT_EQUAL_INT(4, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    params = input_params("chart-1", "dialog");
    cJSON_AddBoolToObject(params, "accept", 0);
    cJSON_AddStringToObject(params, "text", "ignored");
    send_input(&p, params);
    op = wait_recv_op("dialog", 1);
    TEST_ASSERT_FALSE(bool_at(op, "accept"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(op, "text"), "cancel carries no text");
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* menu: an item chose it; no item dismisses it. */
    params = input_params("chart-1", "menu");
    cJSON_AddNumberToObject(params, "item", 2);
    send_input(&p, params);
    op = wait_recv_op("menu", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL_INT(2, int_at(op, "item"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    send_input(&p, input_params("chart-1", "menu"));
    op = wait_recv_op("menu", 1);
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(op, "item"), "dismiss carries no item");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(op));
    cJSON_Delete(op);

    /* Malformed inputs are ignored, never forwarded. */
    send_input(&p, input_params("chart-1", "bogus"));
    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "press");
    cJSON_AddNumberToObject(params, "x", 1.0); /* no y */
    send_input(&p, params);
    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "wiggle");
    cJSON_AddNumberToObject(params, "x", 1.0);
    cJSON_AddNumberToObject(params, "y", 1.0);
    send_input(&p, params);
    params = input_params("chart-1", "pointer");
    cJSON_AddStringToObject(params, "action", "press");
    cJSON_AddStringToObject(params, "button", "side");
    cJSON_AddNumberToObject(params, "x", 1.0);
    cJSON_AddNumberToObject(params, "y", 1.0);
    send_input(&p, params);
    params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 1.0); /* no y */
    send_input(&p, params);
    params = input_params("chart-1", "wheel");
    cJSON_AddStringToObject(params, "x", "1"); /* wrong type */
    cJSON_AddNumberToObject(params, "y", 1.0);
    send_input(&p, params);
    send_input(&p, input_params("chart-1", "key")); /* no key */
    send_input(&p, input_params("chart-1", "text")); /* no text */
    params = input_params("chart-1", "focus");
    cJSON_AddStringToObject(params, "focused", "yes"); /* wrong type */
    send_input(&p, params);
    send_input(&p, input_params("chart-1", "navigate")); /* no url */
    send_input(&p, input_params("chart-1", "history"));  /* no delta */
    send_input(&p, input_params("chart-1", "zoom"));     /* no level */
    send_input(&p, input_params("chart-1", "dialog"));   /* no accept */
    params = input_params("chart-1", "menu");
    cJSON_AddNumberToObject(params, "item", -1);
    send_input(&p, params);
    send_input(&p, input_params("chart-99", "reload")); /* no such view */

    /* A final valid input is the marker: tg reads its ops in order, so once
     * it has logged this key every malformed input sent before it has been
     * processed and dropped. */
    params = input_params("chart-1", "key");
    cJSON_AddStringToObject(params, "key", "F1");
    send_input(&p, params);
    cJSON_Delete(wait_recv_op("key", 2));

    LogEntries l = {0};
    log_load(&l, g_tg_log);
    TEST_ASSERT_EQUAL_INT_MESSAGE(4, log_count_recv_op(&l, "pointer"), "a malformed pointer reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(4, log_count_recv_op(&l, "wheel"), "a malformed wheel reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, log_count_recv_op(&l, "key"), "a malformed key reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "text"), "a malformed text reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, log_count_recv_op(&l, "focus"), "a malformed focus reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "navigate"), "a malformed navigate reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "history"), "a malformed history reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "reload"), "an input for another view reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, log_count_recv_op(&l, "stop"), "a malformed stop reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(4, log_count_recv_op(&l, "zoom"), "a malformed zoom reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, log_count_recv_op(&l, "dialog"), "a malformed dialog reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, log_count_recv_op(&l, "menu"), "a malformed menu reached tg");
    log_free(&l);

    plugin_shutdown(&p);
}

/* Phase 6b: input for a view tg has not opened yet is dropped (core sends
 * media/input only after media/ready, but tg may still be starting): nothing
 * reaches tg until its `open` has gone out, and focus is not forwarded then
 * either. */
static void test_fake_tg_input_ignored_until_open(void) {
    Plugin p;
    open_chart(&p); /* media/ready not sent yet: no tg serve running */

    cJSON *params = input_params("chart-1", "wheel");
    cJSON_AddNumberToObject(params, "x", 1.5);
    cJSON_AddNumberToObject(params, "y", 1.5);
    cJSON_AddNumberToObject(params, "dy", 1);
    send_input(&p, params);
    params = input_params("chart-1", "focus");
    cJSON_AddBoolToObject(params, "focused", 1);
    send_input(&p, params);

    grant_ready(&p, "chart-1", 100, 40, 10, 20, 40, 8);
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l), "no open");
    log_free(&l);

    /* A reload sent now, after the open, does reach tg. */
    send_input(&p, input_params("chart-1", "reload"));
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "reload", 0, 3000, &l),
                             "a reload after the open did not reach tg");
    log_free(&l);
    log_load(&l, g_tg_log);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "wheel"), "a wheel before the open reached tg");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, log_count_recv_op(&l, "focus"), "a focus before the open reached tg");
    log_free(&l);

    plugin_shutdown(&p);
}

/* Phase 6b: tg events with no core surface (hover, page/title/url/loading,
 * console, notice, selection, clipboard, dialog, menu) go to tg-serve.log and
 * never become a media/event. A dialog and a select menu are answered:
 * dialog {accept:false} and menu with no `item` (dismiss), so a page cannot
 * block — both while the view is unfocused and while it is focused (scaffold
 * shows no dialog UI yet); the log line notes which. A non-fatal `error`
 * prints one notice and keeps the view; a fatal one prints the notice and
 * sends media/close {view, reason}. */
static void test_fake_tg_events_logged(void) {
    Plugin p;
    begin_session(&p, 100, 40, 10, 20, 40, 8);

    /* navigate fake:<name> makes fake_tg emit that event set. */
    struct {
        const char *name;
        const char *log_line;
    } logged[] = {
        {"page", "media: tg page view=chart-1 title=Fake title"},
        {"page", "media: tg page view=chart-1 url=https://example.test/page"},
        {"page", "media: tg page view=chart-1 loading=false"},
        {"page", "media: tg serve event title ignored"},
        {"hover", "media: tg hover view=chart-1 link=https://example.test/link"},
        {"hover", "media: tg hover view=chart-1 link=- tooltip=Fake tooltip"},
        {"console", "media: tg console view=chart-1 error: fake console error"},
        {"notice", "media: tg notice view=chart-1: fake notice"},
        {"selection", "media: tg selection view=chart-1: fake selection"},
        {"clipboard", "media: tg clipboard view=chart-1: fake clipboard"},
    };
    const size_t n_logged = sizeof(logged) / sizeof(logged[0]);
    int nav_nth = 0;
    for (size_t i = 0; i < n_logged; i++) {
        cJSON *params = input_params("chart-1", "navigate");
        char url[64];
        snprintf(url, sizeof(url), "fake:%s", logged[i].name);
        cJSON_AddStringToObject(params, "url", url);
        send_input(&p, params);
        cJSON *op = wait_recv_op("navigate", nav_nth++);
        cJSON_Delete(op);
        TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, logged[i].log_line, 3000), logged[i].log_line);
    }

    /* A dialog on the unfocused view is answered Cancel ({accept:false}). */
    cJSON *params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "fake:dialog");
    send_input(&p, params);
    cJSON *op = wait_recv_op("dialog", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_FALSE(bool_at(op, "accept"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(op, "text"));
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(op));
    cJSON_Delete(op);
    TEST_ASSERT_TRUE_MESSAGE(
        file_has_within(g_tg_serve_log,
                        "media: tg dialog view=chart-1 kind=confirm message=Save changes? default=yes "
                        "(unfocused, answered cancel)",
                        3000),
        "the dialog was not logged as unfocused");

    /* Focused too (no dialog UI yet): still Cancel, logged as focused. */
    params = input_params("chart-1", "focus");
    cJSON_AddBoolToObject(params, "focused", 1);
    send_input(&p, params);
    op = wait_recv_op("focus", 0);
    cJSON_Delete(op);
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "fake:dialog");
    send_input(&p, params);
    op = wait_recv_op("dialog", 1);
    TEST_ASSERT_FALSE(bool_at(op, "accept"));
    cJSON_Delete(op);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "(focused, answered cancel)", 3000),
                             "the focused dialog was not logged");

    /* A select menu is dismissed (no `item` field). */
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "fake:menu");
    send_input(&p, params);
    op = wait_recv_op("menu", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(op, "item"), "menu dismiss carries no item");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(op));
    cJSON_Delete(op);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "media: tg menu view=chart-1 items=2 (focused, dismissed)",
                                             3000),
                             "the menu was not logged");

    /* A non-fatal error is one notice, no close, and the view stays. */
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "fake:error");
    send_input(&p, params);
    char *raw = wait_line_method(&p, "notice", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the non-fatal error produced no notice");
    cJSON *line = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_EQUAL_STRING("fake error", str_at(cJSON_GetObjectItem(line, "params"), "text"));
    cJSON_Delete(line);
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/close", 200), "a non-fatal error closed the view");
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "media: tg error view=chart-1 fatal=false: fake error",
                                             3000),
                             "the non-fatal error was not logged");
    send_input(&p, input_params("chart-1", "reload"));
    op = wait_recv_op("reload", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    cJSON_Delete(op);

    /* A fatal error is the notice plus media/close {view, reason}. */
    params = input_params("chart-1", "navigate");
    cJSON_AddStringToObject(params, "url", "fake:fatal");
    send_input(&p, params);
    raw = wait_line_method(&p, "notice", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the fatal error produced no notice");
    line = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_EQUAL_STRING("fake fatal error", str_at(cJSON_GetObjectItem(line, "params"), "text"));
    cJSON_Delete(line);
    raw = wait_line_method(&p, "media/close", 3000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the fatal error sent no media/close");
    line = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(line);
    cJSON *cp = cJSON_GetObjectItem(line, "params");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(cp, "view"));
    TEST_ASSERT_EQUAL_STRING("fake fatal error", str_at(cp, "reason"));
    cJSON_Delete(line);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "media: tg error view=chart-1 fatal=true: fake fatal error",
                                             3000),
                             "the fatal error was not logged");

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "close", 0, 3000, &l),
                             "the fatal error sent tg no close");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(log_find_recv_op(&l, "close", 0), "view"));
    log_free(&l);

    assert_no_media_event(&p, 200);
    plugin_shutdown(&p);
}

/* A frame whose base64 is over the plugin's 8 MiB line cap: tg_client drops
 * the line, notes it in tg-serve.log, and the next event still gets through. */
static void test_fake_tg_over_cap_line(void) {
    snprintf(g_fake_frame, sizeof(g_fake_frame), "1200x1400"); /* 8,962,640 base64 chars */
    Plugin p;
    open_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));

    /* The layout is a small line and arrives; the frame line is dropped. */
    char *raw = wait_line_method(&p, "media/layout", 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout");
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL(40, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    cJSON_Delete(layout);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "over 8388608 bytes; dropped", 5000),
                             "the over-cap line was not logged as dropped");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/frame", 500), "an over-cap frame was forwarded");

    /* The client recovered: a resize's layout comes through. */
    plugin_notify(&p, "media/resize", make_resize("chart-1", 30, 6, 100, 40, 10, 20));
    raw = wait_line_method(&p, "media/layout", 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout after the dropped line");
    layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL(30, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    TEST_ASSERT_EQUAL(6, int_at(cJSON_GetObjectItem(layout, "params"), "rows"));
    cJSON_Delete(layout);
    plugin_shutdown(&p);
}

/* The same over-cap line, but long enough that the skipped remainder is
 * bigger than the reader's whole 8 MiB buffer: the reader empties the buffer
 * and keeps going to the newline instead of reading 0 bytes (which would look
 * like EOF and kill tg serve), so the client stays up and the next op works. */
static void test_fake_tg_over_cap_line_resync(void) {
    snprintf(g_fake_frame, sizeof(g_fake_frame), "2400x1400"); /* 17,925,232 base64 chars */
    Plugin p;
    open_chart(&p);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));

    char *raw = wait_line_method(&p, "media/layout", 15000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout");
    cJSON *layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL(40, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    cJSON_Delete(layout);
    TEST_ASSERT_TRUE_MESSAGE(file_has_within(g_tg_serve_log, "over 8388608 bytes; dropped", 15000),
                             "the over-cap line was not logged as dropped");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/frame", 500), "an over-cap frame was forwarded");
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/close", 500), "the view was closed after the over-cap line");

    /* The client recovered: a resize's layout comes through. */
    plugin_notify(&p, "media/resize", make_resize("chart-1", 30, 6, 100, 40, 10, 20));
    raw = wait_line_method(&p, "media/layout", 15000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/layout after the dropped line");
    layout = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_NOT_NULL(layout);
    TEST_ASSERT_EQUAL(30, int_at(cJSON_GetObjectItem(layout, "params"), "cols"));
    TEST_ASSERT_EQUAL(6, int_at(cJSON_GetObjectItem(layout, "params"), "rows"));
    cJSON_Delete(layout);
    plugin_shutdown(&p);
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

/* fake_tg's own snapshot answer: a snapshot op produces a snapshot event with
 * the request echoed and the source dimensions, and FAKE_TG_NO_SNAPSHOT keeps
 * it silent (the plugin's $FAKE_TG_NO_SNAPSHOT tests cover that). */
static void test_fake_tg_snapshot_event(void) {
    char *serve_argv[] = {(char *)FIXTURE_PATH, "serve", NULL};
    int in_fd = -1, out_fd = -1;
    const pid_t pid = spawn_fake(serve_argv, 1, &in_fd, &out_fd);
    TEST_ASSERT_TRUE(pid > 0);
    for (int i = 0; i < 3; i++) { /* hello, theme, ladybird */
        TEST_ASSERT_GREATER_THAN(0, read_line(out_fd, g_line, sizeof(g_line), 2000));
    }
    const char *snap_op = "{\"op\":\"snapshot\",\"view\":\"chart-1\",\"request\":7,\"width\":1024}\n";
    write_all(in_fd, snap_op, strlen(snap_op));
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, read_line(out_fd, g_line, sizeof(g_line), 3000), "no snapshot event");
    cJSON *ev = cJSON_Parse(g_line);
    TEST_ASSERT_NOT_NULL(ev);
    TEST_ASSERT_EQUAL_STRING("snapshot", str_at(ev, "event"));
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(ev, "view"));
    TEST_ASSERT_EQUAL(7, int_at(ev, "request"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_SOURCE_WIDTH, int_at(ev, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_SOURCE_HEIGHT, int_at(ev, "height"));
    const char *b64 = str_at(ev, "png");
    const size_t want_len = fake_png_bytes(FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    TEST_ASSERT_EQUAL_size_t(fake_png_b64_len(FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT), strlen(b64));
    unsigned char *got = malloc(want_len);
    unsigned char *want = malloc(want_len);
    unsigned char *raw = malloc(fake_png_raw_size(FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT));
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_NOT_NULL(want);
    TEST_ASSERT_NOT_NULL(raw);
    TEST_ASSERT_EQUAL_size_t(want_len, b64_decode(b64, got, want_len));
    fake_png_raw(raw, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    TEST_ASSERT_EQUAL_size_t(want_len,
                             fake_png_build(want, want_len, raw, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT));
    TEST_ASSERT_EQUAL_MEMORY(want, got, want_len);
    assert_png_is_fixture_frame(got, want_len, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    free(raw);
    free(want);
    free(got);
    cJSON_Delete(ev);

    /* open also emits a poster event after the frame. */
    const char *open_op = "{\"op\":\"open\",\"view\":\"chart-1\",\"spec\":{\"chart\":{}},\"cols\":40,\"rows\":8}\n";
    write_all(in_fd, open_op, strlen(open_op));
    int saw_frame = 0, saw_poster = 0;
    for (int i = 0; i < 4; i++) {
        if (read_line(out_fd, g_line, sizeof(g_line), 3000) < 0) break;
        cJSON *j = cJSON_Parse(g_line);
        if (j == NULL) continue;
        const char *name = str_at(j, "event");
        if (strcmp(name, "frame") == 0) saw_frame = 1;
        if (strcmp(name, "poster") == 0) saw_poster = 1;
        cJSON_Delete(j);
        if (saw_frame && saw_poster) break;
    }
    TEST_ASSERT_TRUE_MESSAGE(saw_frame, "no frame event for open");
    TEST_ASSERT_TRUE_MESSAGE(saw_poster, "no poster event for open");
    close(in_fd);
    close(out_fd);
    const int status = spawn_wait(pid, 3000);
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fake_tg did not exit 0 on EOF");
}

/* An op line over fake_tg's own 4 MiB cap is dropped up to its newline (the
 * buffer stops growing) and the next op is still handled. */
static void test_fake_tg_drops_over_cap_op_line(void) {
    char *serve_argv[] = {(char *)FIXTURE_PATH, "serve", NULL};
    int in_fd = -1, out_fd = -1;
    const pid_t pid = spawn_fake(serve_argv, 1, &in_fd, &out_fd);
    TEST_ASSERT_TRUE(pid > 0);
    for (int i = 0; i < 3; i++) { /* hello, theme, ladybird */
        TEST_ASSERT_GREATER_THAN(0, read_line(out_fd, g_line, sizeof(g_line), 2000));
    }
    const size_t big_len = 5u * 1024u * 1024u;
    char *big = malloc(big_len + 4);
    TEST_ASSERT_NOT_NULL(big);
    const char *head = "{\"op\":\"frames\",\"pad\":\"";
    const size_t head_len = strlen(head);
    memcpy(big, head, head_len);
    memset(big + head_len, 'a', big_len - head_len);
    memcpy(big + big_len, "\"}\n", 3);
    write_all(in_fd, big, big_len + 3);
    free(big);
    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_direct_log, log_find_type, "drop", 0, 2000, &l),
                             "fake_tg never logged dropping the over-cap op line");
    TEST_ASSERT_EQUAL(4 * 1024 * 1024, int_at(log_find_type(&l, "drop", 0), "cap"));
    log_free(&l);
    const char *close_op = "{\"op\":\"close\",\"view\":\"chart-1\"}\n";
    write_all(in_fd, close_op, strlen(close_op));
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, read_line(out_fd, g_line, sizeof(g_line), 3000),
                                     "no closed event after the over-cap op line");
    cJSON *closed = cJSON_Parse(g_line);
    TEST_ASSERT_NOT_NULL(closed);
    TEST_ASSERT_EQUAL_STRING("closed", str_at(closed, "event"));
    cJSON_Delete(closed);
    close(in_fd);
    close(out_fd);
    const int status = spawn_wait(pid, 3000);
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fake_tg did not exit 0 on EOF");
}

/* The embed line an open reply carries is the exact markdown a reply may
 * write: a title carrying a bracket or a newline has those written as
 * spaces, since `](` would end the alt text early. */
static void test_tool_embed_line_sanitised(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *reply = tool_call(&p, "media_chart", chart_args(0, "Costs [USD](June)"), 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_EQUAL_STRING("![Costs  USD (June)](media:chart-1)", str_at(res, "embed"));
    cJSON_Delete(res);
    cJSON_Delete(reply);

    plugin_shutdown(&p);
}

/* width and height size the snapshot image: whole pixels from 64 to 4096,
 * and only with `snapshot: true` (a block's cells are core's call). */
static void test_tool_size_validation(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    const char *const kBad = "width and height must be whole pixels from 64 to 4096";
    int ok = 0;

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 50);
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    TEST_ASSERT_EQUAL_STRING(kBad, tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "height", 800.5);
    reply = tool_call(&p, "media_chart", args, 5000, NULL);
    TEST_ASSERT_EQUAL_STRING(kBad, tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 4097);
    reply = tool_call(&p, "media_chart", args, 5000, NULL);
    TEST_ASSERT_EQUAL_STRING(kBad, tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    /* A size without a snapshot names nothing to apply to. */
    args = chart_args(0, NULL);
    cJSON_AddNumberToObject(args, "width", 800);
    reply = tool_call(&p, "media_chart", args, 5000, NULL);
    TEST_ASSERT_EQUAL_STRING("width and height size the snapshot image: pass snapshot: true",
                             tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    /* None of those opened a view or started tg. */
    TEST_ASSERT_NULL_MESSAGE(wait_line_method(&p, "media/open", 200), "a rejected size opened a view");
    TEST_ASSERT_TRUE_MESSAGE(access(g_pid_file, F_OK) != 0, "tg serve started without media/ready");
    plugin_shutdown(&p);
}

/* A headless snapshot asked for at a pixel size: the tg view opens at the
 * cell box whose layout renders it (69x27 cells at a 12x23 px cell for
 * 800x600) and the snapshot op asks for the width. */
static void test_headless_snapshot_size(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init_mode(&p, "oneshot");

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 800);
    cJSON_AddNumberToObject(args, "height", 600);
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    cJSON_Delete(res);
    cJSON_Delete(reply);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(open);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(69, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(27, int_at(open, "rows"));
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL(800, int_at(snap, "width"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* A size whose derived dimension would run past the pixel cap keeps the
 * default view box's shape: `height: 4096` at a 12x23 px cell derives a
 * width of 7123 px, so both are scaled down to 4096x2355 (350x105 cells)
 * instead of a 4096x4096 square. */
static void test_headless_snapshot_size_derived_clamped(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init_mode(&p, "oneshot");

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "height", 4096);
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON_Delete(reply);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(open);
    TEST_ASSERT_EQUAL(350, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(105, int_at(open, "rows"));
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL(4096, int_at(snap, "width"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* A sized image: tg fits an image into its cell box at the image's own
 * aspect, so the view opens at the box the requested aspect asks for
 * (43x13 cells for width 300 at a 12x23 px cell), then the `layout` event's
 * `natural` pixels (390x2800) decide the real one: width 300 scales the
 * image to 300x2154, whose covering box is 25x94 cells, and the snapshot op
 * asks for 300. */
static void test_headless_image_snapshot_size_natural(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init_mode(&p, "oneshot");

    char image_path[PATH_MAX + 32];
    snprintf(image_path, sizeof(image_path), "%s/picture.png", g_home);
    TEST_ASSERT_EQUAL_INT(0, write_text_file(image_path, "not really a png"));
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", image_path);
    cJSON_AddBoolToObject(args, "snapshot", 1);
    cJSON_AddNumberToObject(args, "width", 300);
    cJSON *reply = tool_call(&p, "media_image", args, 5000, NULL);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON_Delete(reply);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(open);
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(43, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(13, int_at(open, "rows"));
    cJSON *resize = log_find_recv_op(&l, "resize", 0);
    TEST_ASSERT_NOT_NULL_MESSAGE(resize, "the image view was never resized to its natural aspect");
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(resize, "view"));
    TEST_ASSERT_EQUAL(25, int_at(resize, "cols"));
    TEST_ASSERT_EQUAL(94, int_at(resize, "rows"));
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL(300, int_at(snap, "width"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* A sized image snapshot in the REPL: the block opens at the requested
 * aspect's box (60x15 cells for 600x300 at a 10x20 px cell), then resizes to
 * the box that covers the image scaled to fit that request (390x2800 into
 * 600x300 is 42x300 -> 5x15 cells), and the snapshot op asks for 42. */
static void test_repl_image_snapshot_size_natural(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    char image_path[PATH_MAX + 32];
    snprintf(image_path, sizeof(image_path), "%s/picture.png", g_home);
    TEST_ASSERT_EQUAL_INT(0, write_text_file(image_path, "not really a png"));
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", image_path);
    cJSON_AddBoolToObject(args, "snapshot", 1);
    cJSON_AddNumberToObject(args, "width", 600);
    cJSON_AddNumberToObject(args, "height", 300);
    const int id = send_tool(&p, "media_image", args);
    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a sized image snapshot call");
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(cJSON_GetObjectItem(open, "params"), "view"));
    cJSON_Delete(open);

    plugin_notify(&p, "media/ready", make_ready("image-1", 40, 8, 100, 40, 10, 20));
    raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the sized image snapshot call did not reply within the 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON_Delete(reply);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *block = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(block, "view"));
    TEST_ASSERT_EQUAL(60, int_at(block, "cols"));
    TEST_ASSERT_EQUAL(15, int_at(block, "rows"));
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "open", 1), "a second (twin) view was opened");
    cJSON *resize = log_find_recv_op(&l, "resize", 0);
    TEST_ASSERT_NOT_NULL_MESSAGE(resize, "the view was never resized to the image's natural aspect");
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(resize, "view"));
    TEST_ASSERT_EQUAL(5, int_at(resize, "cols"));
    TEST_ASSERT_EQUAL(15, int_at(resize, "rows"));
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL_STRING("image-1", str_at(snap, "view"));
    TEST_ASSERT_EQUAL(42, int_at(snap, "width"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* A REPL view with no size argument takes the default view box core granted
 * it, cut down to the terminal: 30 rows here is capped to the terminal's 30
 * less the transcript's chrome (6), so a block is drawn as large as the
 * screen allows instead of a fixed small box. */
static void test_repl_default_view_box(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(0, NULL);
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    cJSON_Delete(reply);
    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a default view");
    free(raw);

    plugin_notify(&p, "media/ready", make_ready("chart-1", 100, 30, 120, 30, 10, 20));

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "fake tg never received open");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(100, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(24, int_at(open, "rows"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* The same box on a terminal narrower than the granted budget: the block is
 * clamped to the terminal's columns (keeping its shape) and to the rows the
 * transcript's chrome leaves. */
static void test_repl_default_view_box_clamped(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(0, NULL);
    cJSON *reply = tool_call(&p, "media_chart", args, 5000, NULL);
    cJSON_Delete(reply);
    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a default view");
    free(raw);

    plugin_notify(&p, "media/ready", make_ready("chart-1", 100, 30, 60, 20, 10, 20));

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "open", 0, 3000, &l),
                             "fake tg never received open");
    cJSON *open = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(open, "view"));
    TEST_ASSERT_EQUAL(60, int_at(open, "cols"));
    TEST_ASSERT_EQUAL(14, int_at(open, "rows"));
    log_free(&l);

    plugin_shutdown(&p);
}

/* The block core closed while the snapshot waited (/clear, a frame too large,
 * the turn ending): the reply fails instead of naming a view that is gone. */
static void test_repl_snapshot_size_block_closed(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 1200);
    cJSON_AddNumberToObject(args, "height", 630);
    const int id = send_tool(&p, "media_chart", args);
    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a sized snapshot call");
    free(raw);

    cJSON *close = cJSON_CreateObject();
    cJSON_AddStringToObject(close, "view", "chart-1");
    cJSON_AddStringToObject(close, "reason", "frame too large");
    plugin_notify(&p, "media/close", close);
    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));

    raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the call did not reply within the 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    int ok = 0;
    TEST_ASSERT_EQUAL_STRING("the view was closed before it could be snapshotted",
                             tool_reply_text(reply, &ok));
    TEST_ASSERT_FALSE(ok);
    cJSON_Delete(reply);

    plugin_shutdown(&p);
}

/* A REPL view asked for at a pixel size is sized itself: the block opens at
 * the cell box those pixels need (137x36 cells at a 10x20 px cell for
 * 1200x630), clamped to the terminal it is drawn in (100 cols here, so
 * 100x26 cells), and the snapshot comes from that same view. The block stays
 * open - the reply embeds it - and nothing else is opened in tg. */
static void test_repl_snapshot_size_block(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 1200);
    cJSON_AddNumberToObject(args, "height", 630);
    const int id = send_tool(&p, "media_chart", args);
    char *raw = wait_line_method(&p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a sized snapshot call");
    cJSON *open = cJSON_Parse(raw);
    free(raw);
    cJSON *op = cJSON_GetObjectItem(open, "params");
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(op, "view"));
    TEST_ASSERT_EQUAL(100, int_at(op, "cols"));
    TEST_ASSERT_EQUAL(30, int_at(op, "rows"));
    cJSON_Delete(open);

    plugin_notify(&p, "media/ready", make_ready("chart-1", 40, 8, 100, 40, 10, 20));
    raw = wait_line_id(&p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the sized snapshot call did not reply within the 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_EQUAL_STRING("![chart](media:chart-1)", str_at(res, "embed"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_HEIGHT, int_at(res, "height"));
    char want_path[PATH_MAX * 2];
    snapshot_path(want_path, sizeof(want_path), "chart-1", 1);
    TEST_ASSERT_EQUAL_STRING(want_path, str_at(cJSON_GetObjectItem(res, "image"), "path"));
    cJSON_Delete(res);
    cJSON_Delete(reply);
    assert_file_is_png_fixture(want_path, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);

    LogEntries l = {0};
    TEST_ASSERT_TRUE_MESSAGE(wait_log_match(g_tg_log, log_find_recv_op, "snapshot", 0, 3000, &l),
                             "fake tg never received a snapshot op");
    cJSON *block = log_find_recv_op(&l, "open", 0);
    TEST_ASSERT_NOT_NULL(block);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(block, "view"));
    TEST_ASSERT_EQUAL(100, int_at(block, "cols"));
    TEST_ASSERT_EQUAL(26, int_at(block, "rows"));
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "open", 1), "a second (twin) view was opened");
    cJSON *snap = log_find_recv_op(&l, "snapshot", 0);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(snap, "view"));
    TEST_ASSERT_EQUAL(1200, int_at(snap, "width"));

    /* The block stays open in tg: the reply embeds it. */
    TEST_ASSERT_NULL_MESSAGE(log_find_recv_op(&l, "close", 0), "the block view was closed");
    log_free(&l);

    plugin_shutdown(&p);
}

/* A chart args object whose option has a calendar: `cell` px cells, a "2026"
 * range (53 week columns), `left` and Monday weeks. */
static cJSON *chart_args_calendar(int snapshot, double cell, int left) {
    cJSON *args = chart_args(snapshot, NULL);
    cJSON *spec = cJSON_GetObjectItem(args, "spec");
    cJSON *cal = cJSON_AddObjectToObject(spec, "calendar");
    cJSON_AddNumberToObject(cal, "cellSize", cell);
    cJSON_AddStringToObject(cal, "range", "2026");
    cJSON_AddNumberToObject(cal, "left", left);
    cJSON *dl = cJSON_AddObjectToObject(cal, "dayLabel");
    cJSON_AddNumberToObject(dl, "firstDay", 1);
    return args;
}

/* Runs a media_chart snapshot call with `args` (owned by the call) in a
 * `term_cols` x `term_rows` terminal of `cw` x `ch` px cells, grants `cols` x
 * `rows` in media/ready and returns the parsed result JSON (caller frees). */
static cJSON *sized_chart_snapshot(Plugin *p, cJSON *args, int term_cols, int term_rows, int cw, int ch, int cols,
                                   int rows) {
    const int id = send_tool(p, "media_chart", args);
    char *raw = wait_line_method(p, "media/open", 2000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "no media/open for a snapshot call");
    free(raw);
    plugin_notify(p, "media/ready", make_ready("chart-1", cols, rows, term_cols, term_rows, cw, ch));
    raw = wait_line_id(p, id, 5000);
    TEST_ASSERT_NOT_NULL_MESSAGE(raw, "the snapshot call did not reply within the 5 s cap");
    cJSON *reply = cJSON_Parse(raw);
    free(raw);
    int ok = 0;
    const char *text = tool_reply_text(reply, &ok);
    TEST_ASSERT_TRUE_MESSAGE(ok, text);
    cJSON *res = cJSON_Parse(text);
    TEST_ASSERT_NOT_NULL(res);
    cJSON_Delete(reply);
    return res;
}

/* The snapshot reply reports the CSS viewport the chart laid out at: the
 * view's cell box in pixels divided by tg's scale ratio (2 here, a retina
 * cell of 14x34 px). A chart designed for a 900 px CSS width is not too big
 * for nothing - these are the numbers it has to fit. */
static void test_snapshot_layout_css_viewport_ratio_two(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *res = sized_chart_snapshot(&p, chart_args(1, NULL), 84, 40, 14, 34, 84, 20);
    TEST_ASSERT_EQUAL_STRING("chart-1", str_at(res, "view"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_WIDTH, int_at(res, "width"));
    TEST_ASSERT_EQUAL(FAKE_PNG_SNAPSHOT_HEIGHT, int_at(res, "height"));
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(84, int_at(layout, "cols"));
    TEST_ASSERT_EQUAL(20, int_at(layout, "rows"));
    TEST_ASSERT_EQUAL(2, int_at(layout, "ratio"));
    TEST_ASSERT_EQUAL(588, int_at(layout, "css_width"));
    TEST_ASSERT_EQUAL(340, int_at(layout, "css_height"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(res, "warning"), "a chart with no fixed geometry warned");
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* On a low-density cell (10x20 px, ratio 1) the same box is as many CSS px as
 * pixels: the ratio comes from tg, never assumed to be 2. */
static void test_snapshot_layout_css_viewport_ratio_one(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *res = sized_chart_snapshot(&p, chart_args(1, NULL), 100, 40, 10, 20, 40, 8);
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(40, int_at(layout, "cols"));
    TEST_ASSERT_EQUAL(8, int_at(layout, "rows"));
    TEST_ASSERT_EQUAL(1, int_at(layout, "ratio"));
    TEST_ASSERT_EQUAL(400, int_at(layout, "css_width"));
    TEST_ASSERT_EQUAL(160, int_at(layout, "css_height"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(res, "warning"), "a 400 CSS px chart warned");
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* A 900x520 px request on a cells-14x34 retina terminal asks for 900 CSS px
 * the chart never gets: the box lands on 84x20 cells (588x340 CSS px), and
 * the reply says so instead of quietly confirming 900x520. A calendar that
 * needs more than 588 CSS px is named in the same warning. */
static void test_snapshot_width_ratio_warning(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args_calendar(1, 13, 28);
    cJSON_AddNumberToObject(args, "width", 900);
    cJSON_AddNumberToObject(args, "height", 520);
    cJSON *res = sized_chart_snapshot(&p, args, 84, 40, 14, 34, 84, 20);
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(588, int_at(layout, "css_width"));
    TEST_ASSERT_EQUAL(340, int_at(layout, "css_height"));
    const char *warning = str_at(res, "warning");
    TEST_ASSERT_NOT_NULL_MESSAGE(warning, "no warning for a request whose CSS layout is smaller than asked");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "the requested 900 px width lays out at 588 CSS px wide"),
                                 warning);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "tg renders 2 device px per CSS px"), warning);
    /* 53 weeks x cellSize 13 + left 28 = 717 CSS px against the 588 px viewport. */
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(warning, "the calendar needs about 717 CSS px wide (53 weeks x cellSize 13 plus left)"), warning);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "but the chart lays out at 588 CSS px wide: it will clip"), warning);
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* A request wider than the terminal is clamped to its columns, and the reply
 * names the clamp rather than reporting the CSS size as if it were asked for. */
static void test_snapshot_width_clamped_warning(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(1, NULL);
    cJSON_AddNumberToObject(args, "width", 2000);
    cJSON_AddNumberToObject(args, "height", 600);
    cJSON *res = sized_chart_snapshot(&p, args, 84, 40, 14, 34, 84, 20);
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(84, int_at(layout, "cols"));
    TEST_ASSERT_EQUAL(588, int_at(layout, "css_width"));
    const char *warning = str_at(res, "warning");
    TEST_ASSERT_NOT_NULL_MESSAGE(warning, "no warning for a clamped width");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "the requested 2000 px width was clamped to the terminal (84 cols)"),
                                 warning);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "the view lays out at 588 CSS px wide"), warning);
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* A calendar that fits the 588 px viewport is not warned about: the guard
 * computes weeks x cellSize, it does not guess from the request. */
static void test_snapshot_calendar_fits_no_warning(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    /* 53 weeks x cellSize 10 + left 28 = 558 CSS px, inside 588. */
    cJSON *res = sized_chart_snapshot(&p, chart_args_calendar(1, 10, 28), 84, 40, 14, 34, 84, 20);
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(res, "warning"), "a calendar that fits was warned about");
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* A grid whose numeric left+right already fills the viewport is named too. */
static void test_snapshot_grid_clip_warning(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args(1, NULL);
    cJSON *grid = cJSON_AddObjectToObject(cJSON_GetObjectItem(args, "spec"), "grid");
    cJSON_AddNumberToObject(grid, "left", 300);
    cJSON_AddNumberToObject(grid, "right", 300);
    cJSON *res = sized_chart_snapshot(&p, args, 84, 40, 14, 34, 84, 20);
    const char *warning = str_at(res, "warning");
    TEST_ASSERT_NOT_NULL_MESSAGE(warning, "no warning for a grid wider than the chart");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(warning, "grid left+right = 600 CSS px do not fit the 588 CSS px wide chart"),
                                 warning);
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* On a ratio 1 terminal the 900x520 request lays out at 900x520 CSS px and
 * nothing is warned about: the guard is driven by tg's real ratio, not by a
 * retina assumption. */
static void test_snapshot_ratio_one_request_fits(void) {
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *args = chart_args_calendar(1, 13, 28);
    cJSON_AddNumberToObject(args, "width", 900);
    cJSON_AddNumberToObject(args, "height", 520);
    cJSON *res = sized_chart_snapshot(&p, args, 100, 40, 10, 20, 90, 26);
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(1, int_at(layout, "ratio"));
    TEST_ASSERT_EQUAL(900, int_at(layout, "css_width"));
    TEST_ASSERT_EQUAL(520, int_at(layout, "css_height"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(res, "warning"),
                             "warned on a ratio 1 terminal where the 900 CSS px chart fits");
    cJSON_Delete(res);
    plugin_shutdown(&p);
}

/* tg's reported ratio wins over the plugin's cell-height fallback: a 10x20 px
 * cell is below the 23 px threshold that would mean ratio 1, but this tg says
 * ratio 2, so the box's pixels lay out at half its size in CSS px. */
static void test_snapshot_layout_uses_tg_reported_ratio(void) {
    snprintf(g_fake_scale, sizeof(g_fake_scale), "2");
    Plugin p;
    plugin_start(&p, 1);
    session_init(&p);

    cJSON *res = sized_chart_snapshot(&p, chart_args(1, NULL), 100, 40, 10, 20, 40, 8);
    cJSON *layout = cJSON_GetObjectItem(res, "layout");
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsObject(layout), "no layout object in the snapshot reply");
    TEST_ASSERT_EQUAL(40, int_at(layout, "cols"));
    TEST_ASSERT_EQUAL(8, int_at(layout, "rows"));
    TEST_ASSERT_EQUAL(2, int_at(layout, "ratio"));
    TEST_ASSERT_EQUAL(200, int_at(layout, "css_width"));
    TEST_ASSERT_EQUAL(80, int_at(layout, "css_height"));
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(res, "warning"), "a chart with no fixed geometry warned");
    cJSON_Delete(res);
    plugin_shutdown(&p);
    g_fake_scale[0] = '\0';
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_platform_hint_table);
    RUN_TEST(test_manifest_tools);
    RUN_TEST(test_manifest_refuses_host_2);
    RUN_TEST(test_manifest_missing_tg);
    RUN_TEST(test_manifest_ready_tg);
    RUN_TEST(test_tool_validation_errors);
    RUN_TEST(test_tool_size_validation);
    RUN_TEST(test_headless_snapshot_size);
    RUN_TEST(test_headless_snapshot_size_derived_clamped);
    RUN_TEST(test_headless_image_snapshot_size_natural);
    RUN_TEST(test_repl_image_snapshot_size_natural);
    RUN_TEST(test_repl_snapshot_size_block);
    RUN_TEST(test_repl_default_view_box);
    RUN_TEST(test_repl_default_view_box_clamped);
    RUN_TEST(test_repl_snapshot_size_block_closed);
    RUN_TEST(test_tool_open_ids_and_titles);
    RUN_TEST(test_tool_embed_line_sanitised);
    RUN_TEST(test_tool_fifth_view_refused_by_core);
    RUN_TEST(test_tool_snapshot);
    RUN_TEST(test_snapshot_non_png_refused);
    RUN_TEST(test_snapshot_deadline_held_frame_fallback);
    RUN_TEST(test_snapshot_deadline_no_frame);
    RUN_TEST(test_tool_close);
    RUN_TEST(test_snapshot_prune_at_start);
    RUN_TEST(test_headless_oneshot_snapshot);
    RUN_TEST(test_headless_without_snapshot_refused);
    RUN_TEST(test_plain_sink_view_no_tg);
    RUN_TEST(test_plain_sink_snapshot);
    RUN_TEST(test_plain_sink_input_dropped);
    RUN_TEST(test_fake_tg_hello_ratio_two);
    RUN_TEST(test_fake_tg_full_session);
    RUN_TEST(test_fake_tg_live_ops);
    RUN_TEST(test_fake_tg_activity_before_open);
    RUN_TEST(test_fake_tg_input_ops);
    RUN_TEST(test_fake_tg_input_ignored_until_open);
    RUN_TEST(test_fake_tg_events_logged);
    RUN_TEST(test_fake_tg_over_cap_line);
    RUN_TEST(test_fake_tg_over_cap_line_resync);
    RUN_TEST(test_fake_tg_no_ctty_fallback_and_args);
    RUN_TEST(test_fake_tg_snapshot_event);
    RUN_TEST(test_fake_tg_drops_over_cap_op_line);
    RUN_TEST(test_snapshot_layout_css_viewport_ratio_two);
    RUN_TEST(test_snapshot_layout_css_viewport_ratio_one);
    RUN_TEST(test_snapshot_width_ratio_warning);
    RUN_TEST(test_snapshot_width_clamped_warning);
    RUN_TEST(test_snapshot_calendar_fits_no_warning);
    RUN_TEST(test_snapshot_grid_clip_warning);
    RUN_TEST(test_snapshot_ratio_one_request_fits);
    RUN_TEST(test_snapshot_layout_uses_tg_reported_ratio);
    return UNITY_END();
}
