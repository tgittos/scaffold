/*
 * media plugin — renders web pages, charts and images as live media blocks
 * through tgk's `tg serve` (protocol 1.3, pinned v0.2.0).
 *
 * Commands: /web <url>, /chart <json>, /image <path>. Each allocates a view,
 * asks core for a block with media/open, and replies at once; frames come back
 * later as media/frame notifications (PNG only: tg's `frames {as:"png"}`).
 *
 * Single-threaded: one poll() over stdin (core's requests and its media notifications)
 * and tg serve's stdout (events). No threads, no shm.
 *
 * The plugin is started with soft = 30 s / 512 MB / 50 MB and unlimited hard
 * limits (core's `media` gate in the `plugin_unrestricted` policy, D2), and
 * raises its own soft limits before it starts tg serve, whose limits are
 * inherited.
 */

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cJSON.h>

#include "media_views.h"
#include "tg_client.h"
#include "tg_probe.h"

/* tg serve's protocol this plugin speaks; hello.protocol is "1.3". */
#define TG_PROTOCOL_MAJOR 1
#define TG_PROTOCOL_MINOR 3

/* The plugin protocol version the host must speak (docs/plugins.md). */
#define MIN_PROTOCOL_VERSION 3

/* tg's PNG frame size cap; it downscales/compresses to fit. */
#define MEDIA_PNG_LIMIT 2097152L

/* Core's requests are one short line; a bigger line is discarded. */
#define INPUT_CAP (1024u * 1024u)

/* --- State --- */

static char g_mode[32];
static int g_repl_mode;
static char g_tg_path[4096];
static char g_cache_dir[4096];
static char g_log_path[4096];
static TgClient *g_tg;
static int g_hello;        /* hello received and its protocol accepted */
static int g_frames_sent;  /* the one frames op has been sent */
static int g_term_cols;    /* the terminal geometry from media/ready / media/resize */
static int g_term_rows;
static int g_cw;           /* the terminal's cell pixel size */
static int g_ch;
static int g_pty_cols;     /* the winsize last applied to tg serve's pty */
static int g_pty_rows;
static int g_pty_cw;
static int g_pty_ch;
static char g_scheme[16] = "dark";
static char g_background[32];
static int g_motion = 1;
static int g_ladybird_missing;
static char g_cap_status[16]; /* the last status reported to core */
static char g_cap_hint[256];

/* SIGTERM/SIGINT end the loop so tg serve is killed and reaped; it does its
 * own setsid(), so core's process-group signal never reaches it. */
static volatile sig_atomic_t g_stop;

static void on_stop_signal(int signo) {
    (void)signo;
    g_stop = 1;
}

/* --- Output --- */

static void write_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = write(fd, data + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        /* stdout gone: core is shutting down. Exit rather than spin. */
        exit(0);
    }
}

/* One JSON-RPC line on stdout. cJSON keeps insertion order, and the
 * media lines must have the key order jsonrpc, method, params. */
static void send_json(cJSON *root) {
    if (root == NULL) return;
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == NULL) return;
    const size_t len = strlen(text);
    char *line = malloc(len + 2);
    if (line != NULL) {
        memcpy(line, text, len);
        line[len] = '\n';
        write_all(1, line, len + 1);
        free(line);
    }
    free(text);
}

static cJSON *response_for(const cJSON *id) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return NULL;
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddItemToObject(root, "id", id != NULL ? cJSON_Duplicate(id, 1) : cJSON_CreateNull());
    return root;
}

static void respond_error(const cJSON *id, int code, const char *message) {
    cJSON *root = response_for(id);
    if (root == NULL) return;
    cJSON *error = cJSON_AddObjectToObject(root, "error");
    if (error != NULL) {
        cJSON_AddNumberToObject(error, "code", code);
        cJSON_AddStringToObject(error, "message", message);
    }
    send_json(root);
}

static void send_notice(const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return;
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "notice");
    cJSON *params = cJSON_AddObjectToObject(root, "params");
    if (params != NULL) cJSON_AddStringToObject(params, "text", text);
    send_json(root);
}

/* A media notification: the method goes in after jsonrpc and the params
 * object is owned by the call. */
static void send_media(const char *method, cJSON *params) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        cJSON_Delete(params);
        return;
    }
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", method);
    if (params != NULL) {
        cJSON_AddItemToObject(root, "params", params);
    } else {
        cJSON_AddItemToObject(root, "params", cJSON_CreateObject());
    }
    send_json(root);
}

static void emit_open(const MediaView *view) {
    cJSON *params = cJSON_CreateObject();
    if (params == NULL) return;
    cJSON_AddStringToObject(params, "view", view->id);
    cJSON_AddNumberToObject(params, "cols", MEDIA_ASK_COLS);
    cJSON_AddNumberToObject(params, "rows", MEDIA_ASK_ROWS);
    cJSON_AddStringToObject(params, "title", view->title != NULL ? view->title : "");
    cJSON_AddStringToObject(params, "kind", media_kind_name(view->kind));
    send_media("media/open", params);
}

static void emit_close(const char *view, const char *reason) {
    cJSON *params = cJSON_CreateObject();
    if (params == NULL) return;
    cJSON_AddStringToObject(params, "view", view);
    cJSON_AddStringToObject(params, "reason", reason != NULL ? reason : "");
    send_media("media/close", params);
}

static void emit_layout(const char *view, int cols, int rows) {
    cJSON *params = cJSON_CreateObject();
    if (params == NULL) return;
    cJSON_AddStringToObject(params, "view", view);
    cJSON_AddNumberToObject(params, "cols", cols);
    cJSON_AddNumberToObject(params, "rows", rows);
    send_media("media/layout", params);
}

static void emit_frame(const char *view, unsigned long long frame, const char *png, int width, int height, int cols,
                       int rows) {
    cJSON *params = cJSON_CreateObject();
    if (params == NULL) return;
    cJSON_AddStringToObject(params, "view", view);
    cJSON_AddNumberToObject(params, "frame", (double)frame);
    cJSON_AddStringToObject(params, "transport", "png");
    cJSON_AddStringToObject(params, "png", png);
    cJSON_AddNumberToObject(params, "width", width);
    cJSON_AddNumberToObject(params, "height", height);
    cJSON_AddNumberToObject(params, "cols", cols);
    cJSON_AddNumberToObject(params, "rows", rows);
    send_media("media/frame", params);
}

static void emit_status(const char *status, const char *hint) {
    cJSON *params = cJSON_CreateObject();
    if (params == NULL) return;
    cJSON_AddStringToObject(params, "status", status);
    if (hint != NULL && hint[0] != '\0') cJSON_AddStringToObject(params, "hint", hint);
    send_media("media/status", params);
}

/* --- Small JSON helpers --- */

static const char *str_of(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(it) && it->valuestring != NULL ? it->valuestring : NULL;
}

static int int_of(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return 0;
    const double v = it->valuedouble;
    if (!(v > 0.0)) return 0;
    if (v >= 2147483647.0) return 2147483647;
    return (int)v;
}

static unsigned long long u64_of(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return 0;
    const double v = it->valuedouble;
    if (!(v > 0.0)) return 0;
    if (v >= 18446744073709551616.0) return 18446744073709551615ULL;
    return (unsigned long long)v;
}

static int bool_of(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    return cJSON_IsTrue(it);
}

/* --- Paths --- */

static void mkdir_parents(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(tmp, 0755);
        *p = '/';
    }
}

/* $SCAFFOLD_HOME, else $HOME/.local/scaffold: tg's poster cache dir and the
 * file its stderr is appended to. */
static void resolve_paths(void) {
    const char *home = getenv("SCAFFOLD_HOME");
    char base[4096];
    if (home != NULL && home[0] != '\0') {
        snprintf(base, sizeof(base), "%s", home);
    } else {
        const char *user = getenv("HOME");
        snprintf(base, sizeof(base), "%s/.local/scaffold", user != NULL && user[0] != '\0' ? user : "/tmp");
    }
    snprintf(g_cache_dir, sizeof(g_cache_dir), "%.4000s/cache/tgk-posters", base);
    snprintf(g_log_path, sizeof(g_log_path), "%.4000s/logs/tg-serve.log", base);
    mkdir_parents(g_log_path);
    mkdir_parents(g_cache_dir);
    mkdir(g_cache_dir, 0755);
}

/* --- Capability --- */

/* Probe every time: `tg` is looked up on PATH and asked for its version, so a
 * tg installed while scaffold runs is picked up by the next command. */
static int capability(const char **status, const char **hint) {
    static char hint_buf[256];
    if (!tg_probe_path(g_tg_path, sizeof(g_tg_path))) {
        *status = "missing";
        *hint = tg_hint();
        return 0;
    }
    char version[32];
    if (!tg_probe_version(g_tg_path, version, sizeof(version))) {
        *status = "partial";
        if (version[0] != '\0') {
            snprintf(hint_buf, sizeof(hint_buf), "tg at %.80s is %.20s; media views need tgk %s (%.100s)",
                     g_tg_path, version, TG_PINNED_VERSION, tg_hint());
        } else {
            snprintf(hint_buf, sizeof(hint_buf), "tg at %.80s did not answer --version; media views need tgk %s",
                     g_tg_path, TG_PINNED_VERSION);
        }
        *hint = hint_buf;
        return 0;
    }
    *status = "ready";
    *hint = "";
    return 1;
}

/* Tell core whenever the capability state changed since the last report.
 * core's ui_media_status needs no view, so a change seen before any
 * media/open (e.g. tg installed mid-session, then /web) still reaches it. */
static void report_capability(const char *status, const char *hint) {
    if (strcmp(status, g_cap_status) == 0 && strcmp(hint, g_cap_hint) == 0) return;
    snprintf(g_cap_status, sizeof(g_cap_status), "%s", status);
    snprintf(g_cap_hint, sizeof(g_cap_hint), "%s", hint);
    emit_status(status, hint);
}

/* --- tg client --- */

static void tg_hooks_init(TgClientHooks *hooks);

static int ensure_tg_client(char *err, size_t errlen) {
    if (g_tg != NULL) return 0;
    TgClientHooks hooks;
    tg_hooks_init(&hooks);
    g_tg = tg_client_new(g_tg_path, g_cache_dir, g_log_path, &hooks);
    if (g_tg == NULL) {
        snprintf(err, errlen, "cannot start tg serve: out of memory");
        return -1;
    }
    return 0;
}

static int start_tg_serve(char *err, size_t errlen) {
    if (ensure_tg_client(err, errlen) != 0) return -1;
    if (tg_client_running(g_tg)) return 0;
    g_hello = 0;
    g_frames_sent = 0;
    if (tg_client_start(g_tg, g_term_cols, g_term_rows, g_cw, g_ch, err, errlen) != 0) return -1;
    /* pty_spawn set this winsize on the slave before fork. */
    g_pty_cols = g_term_cols;
    g_pty_rows = g_term_rows;
    g_pty_cw = g_cw;
    g_pty_ch = g_ch;
    return 0;
}

/* D1: the pty winsize carries the terminal geometry only, and is set only
 * when that geometry changed, so a block-only resize never touches tg's cell
 * size. Call before sending tg a resize: tg re-reads /dev/tty on the resize
 * op. */
static void apply_pty_winsize(void) {
    if (!tg_client_running(g_tg) || g_term_cols <= 0 || g_term_rows <= 0) return;
    if (g_term_cols == g_pty_cols && g_term_rows == g_pty_rows && g_cw == g_pty_cw && g_ch == g_pty_ch) return;
    tg_client_resize_pty(g_tg, g_term_cols, g_term_rows, g_cw, g_ch);
    g_pty_cols = g_term_cols;
    g_pty_rows = g_term_rows;
    g_pty_cw = g_cw;
    g_pty_ch = g_ch;
}

static void send_view_open(MediaView *view) {
    if (view == NULL || view->opened || !g_hello || g_tg == NULL) return;
    if (tg_client_send_open(g_tg, view->id, view->spec, view->cols, view->rows) == 0) view->opened = true;
}

/* Close every view core still shows, then forget it. */
static void close_all_views(const char *reason) {
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view == NULL) continue;
        emit_close(view->id, reason);
        media_views_free(view);
    }
}

/* D15: a tg serve that speaks another protocol fails every view; close them
 * and report the capability as partial so core shows why, and the next
 * command re-probes tg from PATH. */
static void protocol_failed(const char *message) {
    send_notice("%s", message);
    report_capability("partial", message);
    close_all_views("tg protocol mismatch");
    tg_client_stop(g_tg);
}

static void on_hello(void *ctx, const char *protocol, const char *version) {
    (void)ctx;
    (void)version;
    int major = 0, minor = 0;
    char message[256];
    if (protocol == NULL || sscanf(protocol, "%d.%d", &major, &minor) != 2) {
        snprintf(message, sizeof(message),
                 "tg serve sent an unreadable protocol version; media views need %d.%d (tgk %s)", TG_PROTOCOL_MAJOR,
                 TG_PROTOCOL_MINOR, TG_PINNED_VERSION);
        protocol_failed(message);
        return;
    }
    if (major != TG_PROTOCOL_MAJOR || minor < TG_PROTOCOL_MINOR) {
        snprintf(message, sizeof(message), "tg serve speaks protocol %.20s; media views need %d.%d — update tgk to %s",
                 protocol, TG_PROTOCOL_MAJOR, TG_PROTOCOL_MINOR, TG_PINNED_VERSION);
        protocol_failed(message);
        return;
    }
    g_hello = 1;
    /* Theme first, then the one frames op, then the opens (D17, D5). */
    tg_client_send_theme(g_tg, g_scheme, g_background[0] != '\0' ? g_background : NULL, g_motion);
    if (!g_frames_sent) {
        tg_client_send_frames_png(g_tg, MEDIA_PNG_LIMIT);
        g_frames_sent = 1;
    }
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view != NULL && view->ready && view->graphics) send_view_open(view);
    }
}

static void on_layout(void *ctx, const char *view_id, int cols, int rows) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    view->cols = cols;
    view->rows = rows;
    emit_layout(view->id, cols, rows);
}

static void on_frame(void *ctx, const char *view_id, unsigned long long frame, const char *png, int width, int height,
                     int cols, int rows) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    emit_frame(view->id, frame, png, width, height, cols, rows);
}

static void on_closed(void *ctx, const char *view_id) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    char copy[8];
    snprintf(copy, sizeof(copy), "%s", view->id);
    media_views_free(view);
    emit_close(copy, "closed");
}

static void on_error(void *ctx, const char *view_id, const char *message, int fatal) {
    (void)ctx;
    send_notice("%s", message);
    if (!fatal || view_id == NULL) return;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    char copy[8];
    snprintf(copy, sizeof(copy), "%s", view->id);
    media_views_free(view);
    emit_close(copy, message);
}

static void on_ladybird(void *ctx, int ok, const char *message) {
    (void)ctx;
    if (ok) {
        if (!g_ladybird_missing) return;
        g_ladybird_missing = 0;
        emit_status("ready", "");
        return;
    }
    g_ladybird_missing = 1;
    char hint[200];
    snprintf(hint, sizeof(hint), "%s",
             message != NULL && message[0] != '\0'
                 ? message
                 : "tg's web renderer (Ladybird) is unavailable; /image and /chart still work");
    emit_status("partial", hint);
}

static void on_exit(void *ctx) {
    (void)ctx;
    g_hello = 0;
    g_frames_sent = 0;
    send_notice("tg serve exited");
    close_all_views("tg serve exited");
}

static void tg_hooks_init(TgClientHooks *hooks) {
    memset(hooks, 0, sizeof(*hooks));
    hooks->ctx = NULL;
    hooks->on_hello = on_hello;
    hooks->on_layout = on_layout;
    hooks->on_frame = on_frame;
    hooks->on_closed = on_closed;
    hooks->on_error = on_error;
    hooks->on_ladybird = on_ladybird;
    hooks->on_exit = on_exit;
}

/* --- Core to plugin: media notifications --- */

static void on_media_theme(const cJSON *params) {
    const char *scheme = str_of(params, "scheme");
    if (scheme != NULL && (strcmp(scheme, "dark") == 0 || strcmp(scheme, "light") == 0)) {
        snprintf(g_scheme, sizeof(g_scheme), "%s", scheme);
    }
    const cJSON *background = cJSON_GetObjectItem(params, "background");
    if (cJSON_IsString(background) && background->valuestring != NULL && background->valuestring[0] != '\0') {
        snprintf(g_background, sizeof(g_background), "%s", background->valuestring);
    } else {
        g_background[0] = '\0'; /* null: tg keeps its own default, so omit it */
    }
    g_motion = cJSON_IsFalse(cJSON_GetObjectItem(params, "motion")) ? 0 : 1;
    if (g_hello && g_tg != NULL) {
        tg_client_send_theme(g_tg, g_scheme, g_background[0] != '\0' ? g_background : NULL, g_motion);
    }
}

static void on_media_ready(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    if (view == NULL) return;
    const cJSON *terminal = cJSON_GetObjectItem(params, "terminal");
    const cJSON *pixels = cJSON_GetObjectItem(params, "pixels");
    const cJSON *caps = cJSON_GetObjectItem(params, "caps");
    view->ready = true;
    view->cols = int_of(params, "cols");
    view->rows = int_of(params, "rows");
    /** The terminal geometry, never the view budget, sizes the pty (D1). */
    const int term_cols = int_of(terminal, "cols");
    const int term_rows = int_of(terminal, "rows");
    const int cw = int_of(pixels, "cw");
    const int ch = int_of(pixels, "ch");
    if (term_cols > 0 && term_rows > 0) {
        g_term_cols = term_cols;
        g_term_rows = term_rows;
    }
    /* An unreported cell size (0) leaves the last known one alone: writing 0
     * would force tg's 16x34 fallback. */
    if (cw > 0 && ch > 0) {
        g_cw = cw;
        g_ch = ch;
    }
    const char *graphics = str_of(caps, "graphics");
    view->graphics = graphics != NULL && strcmp(graphics, "kitty") == 0 && bool_of(caps, "png");
    if (!view->graphics) return; /* no tg serve: the block stays a text fallback */

    if (g_tg == NULL || !tg_client_running(g_tg)) {
        char err[256];
        if (start_tg_serve(err, sizeof(err)) != 0) {
            char copy[8];
            snprintf(copy, sizeof(copy), "%s", view->id);
            media_views_free(view);
            emit_close(copy, err);
            send_notice("%s", err);
            return;
        }
    }
    apply_pty_winsize();
    send_view_open(view);
}

static void on_media_resize(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    const cJSON *terminal = cJSON_GetObjectItem(params, "terminal");
    const int term_cols = int_of(terminal, "cols");
    const int term_rows = int_of(terminal, "rows");
    if (term_cols > 0 && term_rows > 0) {
        g_term_cols = term_cols;
        g_term_rows = term_rows;
    }
    const cJSON *pixels = cJSON_GetObjectItem(params, "pixels");
    if (pixels != NULL) {
        const int cw = int_of(pixels, "cw");
        const int ch = int_of(pixels, "ch");
        if (cw > 0 && ch > 0) {
            g_cw = cw;
            g_ch = ch;
        }
    }
    /* The pty winsize first (only when the terminal geometry changed), then
     * the resize: tg re-reads /dev/tty for the resize op, so it sees the new
     * size. A block-only resize sends tg the resize alone. */
    apply_pty_winsize();
    if (view == NULL) return;
    view->cols = int_of(params, "cols");
    view->rows = int_of(params, "rows");
    if (view->opened && g_tg != NULL) tg_client_send_resize(g_tg, view->id, view->cols, view->rows);
}

static void on_media_ack(const cJSON *params) {
    const char *view = str_of(params, "view");
    if (view == NULL || g_tg == NULL || !tg_client_running(g_tg)) return;
    tg_client_send_ack(g_tg, view, u64_of(params, "frame"), bool_of(params, "shown"), bool_of(params, "credit"));
}

static void on_media_activity(const cJSON *params) {
    const char *view = str_of(params, "view");
    const char *activity = str_of(params, "activity");
    if (view == NULL || activity == NULL || g_tg == NULL || !tg_client_running(g_tg)) return;
    tg_client_send_activity(g_tg, view, activity);
}

static void on_media_refresh(const cJSON *params) {
    const char *view = str_of(params, "view");
    if (view == NULL || g_tg == NULL || !tg_client_running(g_tg)) return;
    tg_client_send_refresh(g_tg, view);
}

static void on_media_close(const cJSON *params) {
    const char *view_id = str_of(params, "view");
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    if (view->opened && g_tg != NULL && tg_client_running(g_tg)) tg_client_send_close(g_tg, view->id);
    media_views_free(view);
}

static void handle_notification(const char *method, const cJSON *params) {
    if (strcmp(method, "notifications/interrupt") == 0) return; /* no media op is interruptible */
    if (params == NULL || !cJSON_IsObject(params)) return;
    if (strcmp(method, "media/ready") == 0) {
        on_media_ready(params);
    } else if (strcmp(method, "media/theme") == 0) {
        on_media_theme(params);
    } else if (strcmp(method, "media/resize") == 0) {
        on_media_resize(params);
    } else if (strcmp(method, "media/ack") == 0) {
        on_media_ack(params);
    } else if (strcmp(method, "media/activity") == 0) {
        on_media_activity(params);
    } else if (strcmp(method, "media/refresh") == 0) {
        on_media_refresh(params);
    } else if (strcmp(method, "media/close") == 0) {
        on_media_close(params);
    }
}

/* --- Requests --- */

static cJSON *manifest(void) {
    cJSON *result = cJSON_CreateObject();
    if (result == NULL) return NULL;
    cJSON_AddStringToObject(result, "name", "media");
    cJSON_AddNumberToObject(result, "protocol_version", MIN_PROTOCOL_VERSION);
#ifdef PLUGIN_VERSION
    cJSON_AddStringToObject(result, "version", PLUGIN_VERSION);
#else
    cJSON_AddStringToObject(result, "version", "0.0.0");
#endif
    cJSON_AddStringToObject(result, "description",
                            "Renders web pages, charts and images as live media blocks in the transcript (tgk)");
    cJSON *commands = cJSON_AddArrayToObject(result, "commands");
    static const struct {
        const char *name;
        const char *description;
    } kCommands[] = {
        {"web", "Show a web page in the transcript: /web <url>"},
        {"chart", "Render an ECharts option as a chart block: /chart <json>"},
        {"image", "Show an image file in the transcript: /image <path>"},
    };
    for (size_t i = 0; commands != NULL && i < sizeof(kCommands) / sizeof(kCommands[0]); i++) {
        cJSON *command = cJSON_CreateObject();
        if (command == NULL) continue;
        cJSON_AddStringToObject(command, "name", kCommands[i].name);
        cJSON_AddStringToObject(command, "description", kCommands[i].description);
        cJSON_AddBoolToObject(command, "turn", 0);
        cJSON_AddItemToArray(commands, command);
    }
    const char *status = "missing";
    const char *hint = "";
    capability(&status, &hint);
    snprintf(g_cap_status, sizeof(g_cap_status), "%s", status);
    snprintf(g_cap_hint, sizeof(g_cap_hint), "%s", hint);
    cJSON *capabilities = cJSON_AddObjectToObject(result, "capabilities");
    cJSON *media = capabilities != NULL ? cJSON_AddObjectToObject(capabilities, "media") : NULL;
    if (media != NULL) {
        cJSON_AddStringToObject(media, "status", status);
        if (hint[0] != '\0') cJSON_AddStringToObject(media, "hint", hint);
    }
    return result;
}

static void handle_initialize(const cJSON *id, const cJSON *params) {
    const double host = cJSON_GetNumberValue(cJSON_GetObjectItem(params, "protocol_version"));
    if (!(host >= MIN_PROTOCOL_VERSION)) {
        respond_error(id, -32602, "needs a newer scaffold (plugin protocol 3); run scaffold --update");
        return;
    }
    const char *mode = str_of(params, "mode");
    snprintf(g_mode, sizeof(g_mode), "%s", mode != NULL ? mode : "");
    g_repl_mode = mode != NULL && strcmp(mode, "repl") == 0;
    cJSON *root = response_for(id);
    if (root == NULL) return;
    cJSON_AddItemToObject(root, "result", manifest());
    send_json(root);
}

static void trim_arg(const char *args, char *out, size_t len) {
    if (args == NULL) args = "";
    while (*args == ' ' || *args == '\t') args++;
    size_t n = strlen(args);
    while (n > 0 && (args[n - 1] == ' ' || args[n - 1] == '\t')) n--;
    if (n >= len) n = len - 1;
    memcpy(out, args, n);
    out[n] = '\0';
}

static void command_result_error(const cJSON *id, const char *message) {
    cJSON *root = response_for(id);
    if (root == NULL) return;
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) cJSON_AddStringToObject(result, "error", message);
    send_json(root);
}

static void command_result_output(const cJSON *id, const char *message) {
    cJSON *root = response_for(id);
    if (root == NULL) return;
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) cJSON_AddStringToObject(result, "output", message);
    send_json(root);
}

static void handle_command(const cJSON *id, const cJSON *params) {
    const char *name = str_of(params, "name");
    char args[8192];
    trim_arg(str_of(params, "args"), args, sizeof(args));
    if (name == NULL || (strcmp(name, "web") != 0 && strcmp(name, "chart") != 0 && strcmp(name, "image") != 0)) {
        command_result_error(id, "unknown command");
        return;
    }
    if (!g_repl_mode) {
        command_result_error(id, "media views need an interactive terminal session");
        return;
    }
    const char *status = "missing";
    const char *hint = "";
    const int ready = capability(&status, &hint);
    report_capability(status, hint);
    if (!ready) {
        command_result_error(id, hint);
        return;
    }

    char err[256];
    err[0] = '\0';
    char *spec = NULL;
    char *title = NULL;
    MediaKind kind = MEDIA_KIND_WEB;
    char reply[256];
    if (strcmp(name, "web") == 0) {
        kind = MEDIA_KIND_WEB;
        spec = media_spec_web(args, err, sizeof(err));
        if (spec != NULL) title = media_title_web(args);
        snprintf(reply, sizeof(reply), "opening %.200s", args);
    } else if (strcmp(name, "chart") == 0) {
        kind = MEDIA_KIND_CHART;
        spec = media_spec_chart(args, err, sizeof(err));
        if (spec != NULL) title = media_title_chart();
        snprintf(reply, sizeof(reply), "rendering chart");
    } else {
        kind = MEDIA_KIND_IMAGE;
        spec = media_spec_image(args, err, sizeof(err));
        if (spec != NULL) title = media_title_image(args);
        snprintf(reply, sizeof(reply), "showing %.200s", args);
    }
    if (spec == NULL || title == NULL) {
        free(spec);
        free(title);
        command_result_error(id, err[0] != '\0' ? err : "out of memory");
        return;
    }
    MediaView *view = media_views_alloc(kind, spec, title);
    if (view == NULL) {
        free(spec);
        free(title);
        command_result_error(id, "all 4 media views are in use; close one first");
        return;
    }
    emit_open(view);
    char output[300];
    snprintf(output, sizeof(output), "%s in view %s", reply, view->id);
    command_result_output(id, output);
}

static void handle_shutdown(const cJSON *id) {
    cJSON *root = response_for(id);
    if (root != NULL) {
        cJSON *result = cJSON_AddObjectToObject(root, "result");
        if (result != NULL) cJSON_AddBoolToObject(result, "ok", 1);
        send_json(root);
    }
    /* Close every open view first so tg drops their cached posters. */
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view != NULL && view->opened && g_tg != NULL && tg_client_running(g_tg)) {
            tg_client_send_close(g_tg, view->id);
        }
    }
    tg_client_stop(g_tg);
    media_views_reset();
}

/* --- Input --- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    int skipping;
} LineReader;

static void reader_init(LineReader *r) {
    r->cap = 65536;
    r->buf = malloc(r->cap);
    r->len = 0;
    r->skipping = 0;
}

static void reader_free(LineReader *r) {
    free(r->buf);
    r->buf = NULL;
}

/* One complete line, NUL-terminated in place, or NULL when none is ready. */
static char *reader_next(LineReader *r) {
    if (r->buf == NULL) return NULL;
    char *nl = memchr(r->buf, '\n', r->len);
    if (nl == NULL) return NULL;
    const size_t line_len = (size_t)(nl - r->buf);
    const size_t consumed = line_len + 1;
    if (r->skipping) {
        r->skipping = 0;
        memmove(r->buf, r->buf + consumed, r->len - consumed);
        r->len -= consumed;
        return reader_next(r);
    }
    char *line = malloc(line_len + 1);
    if (line != NULL) {
        memcpy(line, r->buf, line_len);
        line[line_len] = '\0';
    }
    memmove(r->buf, r->buf + consumed, r->len - consumed);
    r->len -= consumed;
    return line;
}

static int reader_fill(LineReader *r) {
    if (r->buf == NULL) return -1;
    if (r->len + 1 >= r->cap) {
        if (r->cap >= INPUT_CAP) {
            r->skipping = 1;
            r->len = 0;
        } else {
            size_t next = r->cap * 2;
            if (next > INPUT_CAP) next = INPUT_CAP;
            char *grown = realloc(r->buf, next);
            if (grown == NULL) return -1;
            r->buf = grown;
            r->cap = next;
        }
    }
    const ssize_t n = read(0, r->buf + r->len, r->cap - r->len - 1);
    if (n > 0) {
        r->len += (size_t)n;
        r->buf[r->len] = '\0';
        return 1;
    }
    if (n == 0) return 0;
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return 1;
    return 0;
}

/* Returns 1 to keep running, 0 to exit. */
static int handle_line(const char *line) {
    cJSON *req = cJSON_Parse(line);
    if (req == NULL) return 1;
    const cJSON *id = cJSON_GetObjectItem(req, "id");
    const char *method = str_of(req, "method");
    const cJSON *params = cJSON_GetObjectItem(req, "params");
    int keep_running = 1;
    if (method == NULL) {
        keep_running = 1;
    } else if (id == NULL) {
        handle_notification(method, params);
    } else if (strcmp(method, "initialize") == 0) {
        handle_initialize(id, params);
    } else if (strcmp(method, "command/execute") == 0) {
        handle_command(id, params);
    } else if (strcmp(method, "shutdown") == 0) {
        handle_shutdown(id);
        keep_running = 0;
    } else {
        respond_error(id, -32601, "Unknown method");
    }
    cJSON_Delete(req);
    return keep_running;
}

/* --- Limits --- */

/* Core grants the `media` plugin unlimited hard limits (the
 * `plugin_unrestricted` gate, D2) and leaves it to raise its own soft ones
 * before starting tg serve, which inherits them. */
static void raise_limit(int resource) {
    struct rlimit lim;
    if (getrlimit(resource, &lim) != 0) return;
    lim.rlim_cur = lim.rlim_max;
    setrlimit(resource, &lim);
}

static void raise_own_limits(void) {
    raise_limit(RLIMIT_CPU);
    raise_limit(RLIMIT_AS);
    raise_limit(RLIMIT_FSIZE);
}

int main(void) {
    raise_own_limits();
    signal(SIGPIPE, SIG_IGN);
    signal(SIGWINCH, SIG_IGN);
    signal(SIGTERM, on_stop_signal);
    signal(SIGINT, on_stop_signal);
    resolve_paths();

    LineReader reader;
    reader_init(&reader);
    int running = 1;
    while (running && !g_stop) {
        struct pollfd fds[2];
        int count = 0;
        fds[count].fd = 0;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        count++;
        const int tg_fd = tg_client_fd(g_tg);
        if (tg_fd >= 0) {
            fds[count].fd = tg_fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            count++;
        }
        const int ready = poll(fds, (nfds_t)count, 250);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) break;
        if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP)) != 0) {
            const int fill = reader_fill(&reader);
            for (;;) {
                char *line = reader_next(&reader);
                if (line == NULL) break;
                if (line[0] != '\0') running = handle_line(line);
                free(line);
                if (!running) break;
            }
            if (fill == 0) running = 0;
        }
        if (running && count > 1 && fds[1].revents != 0) tg_client_pump(g_tg);
    }
    tg_client_free(g_tg);
    g_tg = NULL;
    media_views_reset();
    reader_free(&reader);
    return 0;
}
