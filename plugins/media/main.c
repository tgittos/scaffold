/*
 * media plugin — renders web pages, charts and images as media views through
 * tgk's `tg serve` (protocol 1.3, pinned v0.2.0).
 *
 * Tools (no slash commands): media_chart, media_web, media_image and
 * media_close, registered by core as plugin_media_media_*. A tool call with
 * `snapshot: true` sends tg a `snapshot` op, waits for its `snapshot` event in
 * a nested poll (4 s deadline, inside core's 5 s tool cap), writes the PNG
 * under $SCAFFOLD_HOME/cache/media-snapshots/ and replies with the image.path
 * JSON that makes the model receive it as an image attachment.
 *
 * View size: the three open tools take optional `width`/`height` pixels
 * (64..4096). A sizing call gets its cell box from them (`snapshot_box()`)
 * before tg's `open`, so a chart or web page lays out at that pixel size. An
 * image is fitted into its box by tg, so a sized image view takes its final
 * box from the content's own pixels in tg's `layout` event (`natural`,
 * `size_natural_view()`) and resizes once. The view is the transcript block
 * in the REPL and the snapshot-only view headless, so the block is drawn at
 * the size asked for; a block is never wider than the terminal
 * (`clamp_cols_to_terminal()`), and without a size it takes the default view
 * box cut down to the terminal (`default_repl_box()`). The reply's
 * `width`/`height` are the PNG's own pixels, read from its IHDR.
 *
 * Single-threaded: one poll() over stdin (core's requests and its media notifications)
 * and tg serve's stdout (events). No threads, no shm.
 *
 * Live views: core's media/activity (focused|visible|background|hidden fps),
 * media/refresh (republish after scroll-back), media/credit (restore publish
 * credit) and media/resize (view budget, plus the pty's terminal geometry
 * when that changed) are forwarded to tg's matching ops; tg's `layout` event
 * becomes media/layout; its `cell` event replaces the cell size a sized
 * snapshot is boxed on.
 *
 * Input: core's `media/input {view, kind, ...}` notifications are forwarded
 * to tg's matching input ops (`pointer`, `wheel`, `key`, `text`, `focus`,
 * `navigate`, `history`, `reload`, `stop`, `zoom`, `dialog`, `menu`). The
 * plugin owns the Shift-wheel inversion: when `shift` is set the wheel's
 * `dy` sign is flipped, because tg serve passes `shift` through without
 * inverting. `zoom` is clamped to tg's 0.3..5.0 range before it is sent.
 * Input is only forwarded to an opened graphics view; a malformed input
 * (unknown kind, missing field) is ignored.
 *
 * tg's `hover`, `page` (title/url/loading), `console`, `notice`, `selection`,
 * `clipboard`, `dialog` and `menu` events have no `media/event` surface: they
 * are logged to tg-serve.log, and a dialog/menu is answered Cancel/dismiss so
 * a page cannot block. An `error` prints a one-line notice and a fatal one
 * also sends tg `close`, forgets the view and emits `media/close`.
 *
 * Activity that arrives before the view's tg `open` has gone out (tg is still
 * starting, which core does not wait for) is not dropped: the newest value is
 * kept on the view and sent as the `open`'s activity.
 *
 * Modes: in `repl` the tools open, close and snapshot views in the transcript;
 * in every other mode (`oneshot`, `json`, `subagent`, `worker`, `supervisor`)
 * there is no transcript block, so only `snapshot: true` works and it runs
 * headless: tg is spawned on a fixed-geometry pty, no media/open is sent, no
 * frame reaches core, and the view is closed after the snapshot.
 *
 * The plugin is started with soft = 30 s / 512 MB / 50 MB and unlimited hard
 * limits (core's `media` gate in the `plugin_unrestricted` policy, D2), and
 * raises its own soft limits before it starts tg serve, whose limits are
 * inherited.
 */

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cJSON.h>

#include "chart_fit.h"
#include "media_views.h"
#include "snapshot.h"
#include "tg_client.h"
#include "tg_probe.h"

/* tg serve's protocol this plugin speaks; hello.protocol is "1.3". */
#define TG_PROTOCOL_MAJOR 1
#define TG_PROTOCOL_MINOR 3

/* The plugin protocol version the host must speak (docs/plugins.md). */
#define MIN_PROTOCOL_VERSION 3

/* tg's PNG frame size cap; it downscales/compresses to fit. */
#define MEDIA_PNG_LIMIT 2097152L

/* The width a snapshot asks tg to render at (tg clamps 64..4096, default 1280;
 * it never upscales, so a narrow view is sent at its own size). */
#define SNAPSHOT_WIDTH 1024

/* The snapshot pixel size the tools' width/height accept: inside tg's own
 * snapshot width clamp, 64..4096 px. A view's cell box is tg's 1..1000
 * cells. */
#define SNAP_MIN_PX 64
#define SNAP_MAX_PX 4096
#define TG_MAX_CELLS 1000

/* How many cell-box widths past the narrowest one that holds the requested
 * width `snapshot_box()` tries when it fits the height. tg renders a
 * snapshot at the layout's aspect, and the cell grid is coarse (a 12x23 px
 * cell headless, the terminal's cell in the REPL), so only some widths have
 * a height that lands on the requested pixels; scanning this far finds an
 * exact one for virtually every request (the first match wins, so the box
 * stays as small as it can). */
#define SNAP_BOX_SCAN 400

/* The snapshot wait: inside core's 5 s plugin tool cap (PLUGIN_TIMEOUT_MS),
 * leaving headroom for tg to answer or the held-frame fallback to reply. */
#define SNAPSHOT_DEADLINE_MS 4000

/* How long a sized view waits for the `layout` event that tells it the
 * content's own pixels (`natural`) before it snapshots on the box it opened
 * with anyway. tg answers an `open` with a `layout` in well under this. */
#define SNAP_LAYOUT_GRACE_MS 400

/* Headless (non-repl) snapshot geometry (D18): 100x40 cells of 12x23 px ->
 * cell 12x23, ratio 2.0; the view opens at 100x30. */
#define HEADLESS_TERM_COLS 100
#define HEADLESS_TERM_ROWS 40
#define HEADLESS_CW 12
#define HEADLESS_CH 23
#define HEADLESS_VIEW_COLS 100
#define HEADLESS_VIEW_ROWS 30

/* Rows a media block leaves to the transcript's chrome (input row, status
 * line, activity and agents rows) when it sizes itself to the terminal. */
#define REPL_CHROME_ROWS 6

/* Core's requests are one short line; a bigger line is discarded. */
#define INPUT_CAP (1024u * 1024u)

/* --- State --- */

static char g_mode[32];
static int g_repl_mode;
static char g_tg_path[4096];
static char g_cache_dir[4096];
static char g_snap_dir[4096];
static char g_log_path[4096];
static TgClient *g_tg;
static int g_hello;        /* hello received and its protocol accepted */
static int g_frames_sent;  /* the one frames op has been sent */
static int g_term_cols;    /* the terminal geometry from media/ready / media/resize */
static int g_term_rows;
static int g_cw;           /* the terminal's cell pixel size */
static int g_ch;
static int g_cell_w;       /* the cell pixel size tg reported in its hello */
static int g_cell_h;
static double g_ratio;     /* tg's scale factor from hello/cell (0 = unreported) */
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
static unsigned long long g_snapshot_request; /* per-plugin snapshot request counter */
static char g_tg_failure[256];                /* why tg (or a view) went away while a snapshot waited */

/* SIGTERM/SIGINT end the loop so tg serve is killed and reaped; it does its
 * own setsid(), so core's process-group signal never reaches it. */
static volatile sig_atomic_t g_stop;

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_stop_signal(int signo) {
    (void)signo;
    g_stop = 1;
}

static void tg_hooks_init(TgClientHooks *hooks);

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

/* A tool/execute reply: {"success":bool,"result":"<text>"}. The text is
 * exactly what the model receives. */
static void tool_reply(const cJSON *id, int success, const char *text) {
    cJSON *root = response_for(id);
    if (root == NULL) return;
    cJSON *result = cJSON_AddObjectToObject(root, "result");
    if (result != NULL) {
        cJSON_AddBoolToObject(result, "success", success ? 1 : 0);
        cJSON_AddStringToObject(result, "result", text != NULL ? text : "");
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

/* A finite JSON number, 1 when found. */
static int number_of(const cJSON *obj, const char *key, double *out) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it) || !isfinite(it->valuedouble)) return 0;
    *out = it->valuedouble;
    return 1;
}

/* A string from `src`, or from `fallback` when `src` is not the notification
 * object (a pointer nested in a `pointer` object). */
static const char *str_of_either(const cJSON *src, const cJSON *fallback, const char *key) {
    const char *value = str_of(src, key);
    if (value != NULL || fallback == NULL) return value;
    return str_of(fallback, key);
}

static int number_of_either(const cJSON *src, const cJSON *fallback, const char *key, double *out) {
    if (number_of(src, key, out)) return 1;
    return fallback != NULL && number_of(fallback, key, out);
}

static char *dup_string(const char *text) {
    const size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (out != NULL) memcpy(out, text, len + 1);
    return out;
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

/* $SCAFFOLD_HOME, else $HOME/.local/scaffold: tg's poster cache dir, the
 * snapshot dir and the file tg's stderr is appended to. */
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
    snprintf(g_snap_dir, sizeof(g_snap_dir), "%.4000s/cache/media-snapshots", base);
    snprintf(g_log_path, sizeof(g_log_path), "%.4000s/logs/tg-serve.log", base);
    mkdir_parents(g_log_path);
    mkdir_parents(g_cache_dir);
    mkdir(g_cache_dir, 0755);
}

/* --- Capability --- */

/* Probe every time: `tg` is looked up on PATH and asked for its version, so a
 * tg installed while scaffold runs is picked up by the next tool call. */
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
 * media/open still reaches it. */
static void report_capability(const char *status, const char *hint) {
    if (strcmp(status, g_cap_status) == 0 && strcmp(hint, g_cap_hint) == 0) return;
    snprintf(g_cap_status, sizeof(g_cap_status), "%s", status);
    snprintf(g_cap_hint, sizeof(g_cap_hint), "%s", hint);
    emit_status(status, hint);
}

/* --- tg client --- */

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

/* A non-repl session has no terminal geometry to inherit: tg gets the fixed
 * headless pty (100x40 cells of 12x23 px). */
static int start_tg_serve_headless(char *err, size_t errlen) {
    if (ensure_tg_client(err, errlen) != 0) return -1;
    if (tg_client_running(g_tg)) return 0;
    g_hello = 0;
    g_frames_sent = 0;
    if (tg_client_start(g_tg, HEADLESS_TERM_COLS, HEADLESS_TERM_ROWS, HEADLESS_CW, HEADLESS_CH, err, errlen) != 0)
        return -1;
    g_pty_cols = HEADLESS_TERM_COLS;
    g_pty_rows = HEADLESS_TERM_ROWS;
    g_pty_cw = HEADLESS_CW;
    g_pty_ch = HEADLESS_CH;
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

/* The activity tg's `open` carries: the last media/activity core sent for the
 * view, or tg's default (hidden for a plain-sink snapshot, visible otherwise)
 * when core has sent none yet. */
static const char *open_activity(const MediaView *view) {
    if (view->activity[0] != '\0') return view->activity;
    return view->hidden_activity ? "hidden" : "visible";
}

/* The cell's pixel size tg lays every view out on: what its hello reported,
 * else the terminal's, else the headless pty's 12x23. */
static void cell_pixels(int *cw, int *ch) {
    if (g_cell_w > 0 && g_cell_h > 0) {
        *cw = g_cell_w;
        *ch = g_cell_h;
    } else if (g_cw > 0 && g_ch > 0) {
        *cw = g_cw;
        *ch = g_ch;
    } else {
        *cw = HEADLESS_CW;
        *ch = HEADLESS_CH;
    }
}

/* tg's scale factor: the device pixels it renders a CSS pixel at. hello and
 * cell report it (2 on a retina cell, 1 on a low-density one); when tg has
 * not said, the cell-height threshold tg documents is the fallback (2 at 23
 * px and above, else 1). */
static double scale_factor(void) {
    if (g_ratio >= 1.0) return g_ratio;
    int cw = 0, ch = 0;
    cell_pixels(&cw, &ch);
    return ch >= 23 ? 2.0 : 1.0;
}

/* The CSS viewport `view` lays its content out at: the view's cell box in
 * device pixels divided by tg's scale factor. A chart or a web page fills
 * that CSS box, so its option is laid out in CSS px at this size, while the
 * snapshot PNG stays the box's own pixels. */
static void view_css_viewport(const MediaView *view, int *css_w, int *css_h) {
    int cw = 0, ch = 0;
    cell_pixels(&cw, &ch);
    const double r = scale_factor();
    const int cols = view != NULL && view->cols > 0 ? view->cols : 0;
    const int rows = view != NULL && view->rows > 0 ? view->rows : 0;
    *css_w = (int)((double)cols * (double)cw / r + 0.5);
    *css_h = (int)((double)rows * (double)ch / r + 0.5);
}

/* Fill in the dimension a size request left out: it keeps the default view
 * box's shape (HEADLESS_VIEW_COLS x HEADLESS_VIEW_ROWS cells). When that
 * derivation would run past the pixel cap, the given dimension is scaled
 * down with it so the shape holds. */
static void snapshot_derive(int *want_w, int *want_h, int cw, int ch) {
    const double box_w = (double)HEADLESS_VIEW_COLS * cw;
    const double box_h = (double)HEADLESS_VIEW_ROWS * ch;
    double derived;
    if (*want_w <= 0 && *want_h > 0) {
        derived = (double)*want_h * box_w / box_h + 0.5;
        if (derived > SNAP_MAX_PX) {
            *want_h = (int)((double)*want_h * (double)SNAP_MAX_PX / derived + 0.5);
            derived = SNAP_MAX_PX;
        }
        *want_w = (int)derived;
    } else if (*want_h <= 0 && *want_w > 0) {
        derived = (double)*want_w * box_h / box_w + 0.5;
        if (derived > SNAP_MAX_PX) {
            *want_w = (int)((double)*want_w * (double)SNAP_MAX_PX / derived + 0.5);
            derived = SNAP_MAX_PX;
        }
        *want_h = (int)derived;
    }
}

/* The cell box whose tg layout renders a `want_w` x `want_h` snapshot, and
 * the width the snapshot op must ask for.
 *
 * tg lays a view out at cols*cw x rows*ch pixels and answers a snapshot of it
 * at out_w = min(width, cols*cw, 4096) wide and out_h = floor(out_w *
 * rows*ch / (cols*cw)) high: the layout's aspect decides the shape, the
 * layout's width is a floor under the requested width (tg never upscales) and
 * the `width` field the size. So the box must be at least ceil(want_w / cw)
 * cells wide, and its aspect as close to want_w:want_h as the cell grid
 * allows; the first box that lands exactly on the height wins. A missing
 * dimension keeps the default view box's shape (see `snapshot_derive()`).
 * This is the whole story for a chart or a web page, whose layout IS the box;
 * an image is fitted into the box instead, so its box comes from its own
 * pixels (see `on_layout()`). Returns 0 on success, -1 when it cannot be
 * placed. */
static int snapshot_box(int want_w, int want_h, int cw, int ch, int *out_cols, int *out_rows, int *out_width) {
    if (cw <= 0 || ch <= 0) return -1;
    if (want_w <= 0 && want_h <= 0) return -1;
    snapshot_derive(&want_w, &want_h, cw, ch);
    if (want_w < SNAP_MIN_PX) want_w = SNAP_MIN_PX;
    if (want_w > SNAP_MAX_PX) want_w = SNAP_MAX_PX;
    if (want_h < SNAP_MIN_PX) want_h = SNAP_MIN_PX;
    if (want_h > SNAP_MAX_PX) want_h = SNAP_MAX_PX;

    const int cols_lo = (want_w + cw - 1) / cw;
    if (cols_lo > TG_MAX_CELLS) return -1;
    int best_err = -1, best_cols = 0, best_rows = 0;
    for (int cols = cols_lo; cols <= TG_MAX_CELLS && cols <= cols_lo + SNAP_BOX_SCAN; cols++) {
        const long long lw = (long long)cols * cw;
        const long long den = (long long)want_w * ch;
        const int ideal = (int)((lw * want_h + den / 2) / den);
        for (int d = -1; d <= 1; d++) {
            const int rows = ideal + d;
            if (rows < 1 || rows > TG_MAX_CELLS) continue;
            const long long out_h = ((long long)want_w * rows * ch) / lw;
            const int err = (int)(out_h >= want_h ? out_h - want_h : want_h - out_h);
            if (best_err < 0 || err < best_err) {
                best_err = err;
                best_cols = cols;
                best_rows = rows;
            }
        }
        if (best_err == 0) break;
    }
    if (best_err < 0) return -1;
    *out_cols = best_cols;
    *out_rows = best_rows;
    *out_width = want_w;
    return 0;
}

/* A transcript block is drawn in the transcript, so it can never be wider
 * than the terminal: a box wider than the terminal's cells is scaled down to
 * it, keeping its shape. Height is not capped - a tall view scrolls. */
static void clamp_cols_to_terminal(int *cols, int *rows) {
    if (g_term_cols <= 0 || *cols <= g_term_cols) return;
    const int r = (int)(((long long)*rows * g_term_cols + *cols / 2) / *cols);
    *cols = g_term_cols;
    *rows = r > 0 ? r : 1;
}

/* The cell box a REPL block gets when the call asked for no pixel size: the
 * budget core granted it (the ask in `media/open`, which core may clamp) cut
 * down to the terminal - never wider than the terminal, and leaving the
 * transcript's chrome its rows. An image fits into this box at its own
 * aspect and tg reports the hugged layout, so the block ends up the image's
 * own size; a chart or a web page lays out at the box. */
static void default_repl_box(int *cols, int *rows) {
    int c = *cols, r = *rows;
    clamp_cols_to_terminal(&c, &r);
    if (g_term_rows > 0) {
        const int max_rows = g_term_rows > REPL_CHROME_ROWS ? g_term_rows - REPL_CHROME_ROWS : 1;
        if (r > max_rows) r = max_rows;
    }
    *cols = c > 0 ? c : 1;
    *rows = r > 0 ? r : 1;
}

/* A view's cell box, once, just before its tg open: by then hello has
 * reported the cell size, and in the REPL media/ready has started tg. A
 * sized view (width/height arguments) gets the box `snapshot_box()` derives
 * from them, a headless view without one keeps its default box, and a REPL
 * block without one gets `default_repl_box()`. */
static void size_snapshot_view(MediaView *view) {
    if (view == NULL || view->sized) return;
    if (view->want_w <= 0 && view->want_h <= 0) {
        if (!view->headless) default_repl_box(&view->cols, &view->rows);
        view->sized = true;
        return;
    }
    int cw = 0, ch = 0;
    cell_pixels(&cw, &ch);
    int cols = 0, rows = 0, width = 0;
    if (snapshot_box(view->want_w, view->want_h, cw, ch, &cols, &rows, &width) == 0) {
        const int want_cols = cols;
        if (!view->headless) clamp_cols_to_terminal(&cols, &rows);
        view->box_clamped = cols < want_cols;
        view->cols = cols;
        view->rows = rows;
        view->snap_w = width;
    }
    view->sized = true;
}

static void send_view_open(MediaView *view) {
    if (view == NULL || view->opened || !g_hello || g_tg == NULL) return;
    if (!view->graphics && !view->wants_snapshot) return;
    size_snapshot_view(view);
    if (tg_client_send_open(g_tg, view->id, view->spec, view->cols, view->rows, open_activity(view)) == 0) {
        view->opened = true;
        view->opened_ms = now_ms();
    }
}

/* Close every view core still shows, then forget it. */
static void close_all_views(const char *reason) {
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view == NULL) continue;
        if (!view->headless) emit_close(view->id, reason);
        media_views_free(view);
    }
}

/* D15: a tg serve that speaks another protocol fails every view; close them
 * and report the capability as partial so core shows why, and the next
 * tool call re-probes tg from PATH. */
static void protocol_failed(const char *message) {
    snprintf(g_tg_failure, sizeof(g_tg_failure), "%s", message);
    send_notice("%s", message);
    report_capability("partial", message);
    close_all_views("tg protocol mismatch");
    tg_client_stop(g_tg);
}

static void on_hello(void *ctx, const char *protocol, const char *version, int cell_w, int cell_h, double ratio) {
    (void)ctx;
    (void)version;
    if (cell_w > 0 && cell_h > 0) {
        g_cell_w = cell_w;
        g_cell_h = cell_h;
    }
    if (ratio >= 1.0) g_ratio = ratio;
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
    g_tg_failure[0] = '\0';
    /* Theme first, then the one frames op, then the opens (D17, D5). */
    tg_client_send_theme(g_tg, g_scheme, g_background[0] != '\0' ? g_background : NULL, g_motion);
    if (!g_frames_sent) {
        tg_client_send_frames_png(g_tg, MEDIA_PNG_LIMIT);
        g_frames_sent = 1;
    }
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view == NULL || !view->ready) continue;
        if (view->graphics || view->wants_snapshot) send_view_open(view);
    }
}

/* A sized view whose content is fitted into its box (an image, whose `layout`
 * carries tg's `natural` pixels) gets a second, final box from those pixels:
 * the box is set to the size the request scales the content to, so the
 * content fills it and the snapshot op's `width` lands on the pixel asked
 * for. Charts and web pages report no `natural`: their layout IS the box
 * `size_snapshot_view()` already sent. Called on every `layout`, so the
 * relayout of that resize clears the wait. */
static void size_natural_view(MediaView *view, int cols, int rows, int nat_w, int nat_h) {
    if (view->want_w <= 0 && view->want_h <= 0) return;
    if (view->nat_sized) {
        /* The relayout of the resize below arrived: the snapshot op may go
         * out now. A layout for any other box is not that relayout. */
        if (view->snap_resize_pending && cols == view->box_cols && rows == view->box_rows) {
            view->snap_resize_pending = false;
        }
        return;
    }
    view->nat_sized = true;
    int target_w = 0, target_h = 0;
    if (snapshot_fit(view->want_w, view->want_h, nat_w, nat_h, &target_w, &target_h) != 0) return;
    int cw = 0, ch = 0;
    cell_pixels(&cw, &ch);
    if (cw <= 0 || ch <= 0) return;
    /* The box only has to COVER the target: tg fits the image into it at the
     * image's own aspect either way, and a box smaller than the target in
     * either dimension would cap the snapshot below the pixels asked for. */
    int want_cols = (target_w + cw - 1) / cw;
    int want_rows = (target_h + ch - 1) / ch;
    if (want_cols < 1 || want_rows < 1 || want_cols > TG_MAX_CELLS || want_rows > TG_MAX_CELLS) return;
    if (!view->headless) clamp_cols_to_terminal(&want_cols, &want_rows);
    view->snap_w = target_w;
    if (want_cols == cols && want_rows == rows) return; /* already that box */
    view->cols = want_cols;
    view->rows = want_rows;
    view->box_cols = want_cols;
    view->box_rows = want_rows;
    view->snap_resize_pending = true;
    if (g_tg != NULL) tg_client_send_resize(g_tg, view->id, want_cols, want_rows);
}

static void on_layout(void *ctx, const char *view_id, int cols, int rows, int width, int height, int nat_w, int nat_h) {
    (void)ctx;
    (void)width;
    (void)height;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    view->cols = cols;
    view->rows = rows;
    size_natural_view(view, cols, rows, nat_w, nat_h);
    if (view->headless || !view->graphics) return; /* no core block is driven */
    emit_layout(view->id, view->cols, view->rows);
}

/* tg re-read its tty on a resize and its cell size changed: the grid a sized
 * snapshot is boxed on is tg's, so take its word for it. */
static void on_cell(void *ctx, int cell_w, int cell_h, double ratio) {
    (void)ctx;
    if (cell_w > 0 && cell_h > 0) {
        g_cell_w = cell_w;
        g_cell_h = cell_h;
    }
    if (ratio >= 1.0) g_ratio = ratio;
}

static void on_frame(void *ctx, const char *view_id, unsigned long long frame, const char *png, int width, int height,
                     int cols, int rows) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    /* Keep the newest frame for the snapshot deadline fallback (D18). */
    media_views_hold_frame(view, png, width, height, frame);
    if (view->headless || !view->graphics) return; /* frames are not shown */
    emit_frame(view->id, frame, png, width, height, cols, rows);
}

static void on_closed(void *ctx, const char *view_id) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    char copy[sizeof(view->id)];
    snprintf(copy, sizeof(copy), "%s", view->id);
    const bool headless = view->headless;
    media_views_free(view);
    if (!headless) emit_close(copy, "closed");
}

static void on_error(void *ctx, const char *view_id, const char *message, int fatal) {
    (void)ctx;
    send_notice("%s", message);
    if (!fatal || view_id == NULL) return;
    snprintf(g_tg_failure, sizeof(g_tg_failure), "%s", message);
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    char copy[sizeof(view->id)];
    snprintf(copy, sizeof(copy), "%s", view->id);
    const bool headless = view->headless;
    /* Close the tg view before forgetting it, so tg drops its cached poster
     * and later dialog/menu events for it have nothing to block on. */
    if (view->opened && g_tg != NULL && tg_client_running(g_tg)) tg_client_send_close(g_tg, view->id);
    media_views_free(view);
    if (!headless) emit_close(copy, message);
}

/* A page dialog: scaffold shows none, so every one is answered Cancel so the
 * page cannot block, and noted in the log with whether the view was focused
 * (tg only raises one while a view is focused). */
static void on_dialog(void *ctx, const char *view_id, const char *kind, const char *message,
                      const char *default_text) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return; /* the view is gone: nothing to answer for */
    const char *focus = view->focused ? "focused" : "unfocused";
    if (default_text != NULL) {
        tg_client_log(g_tg, "media: tg dialog view=%s kind=%s message=%s default=%s (%s, answered cancel)", view->id,
                      kind, message, default_text, focus);
    } else {
        tg_client_log(g_tg, "media: tg dialog view=%s kind=%s message=%s (%s, answered cancel)", view->id, kind,
                      message, focus);
    }
    tg_client_send_dialog(g_tg, view->id, 0, NULL);
}

/* A page select menu: dismissed (tg `menu` with no `item`) so the page cannot
 * block, and noted in the log with its item count and focus state. */
static void on_menu(void *ctx, const char *view_id, int items) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    tg_client_log(g_tg, "media: tg menu view=%s items=%d (%s, dismissed)", view->id, items,
                  view->focused ? "focused" : "unfocused");
    tg_client_send_menu(g_tg, view->id, 0, 0);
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
                 : "tg's web renderer (Ladybird) is unavailable; media_image and media_chart still work");
    emit_status("partial", hint);
}

/* A snapshot event: routed to the view's pending request by (view, request);
 * a late answer for a request already given up on (or another view's) is
 * ignored. */
static void on_snapshot(void *ctx, const char *view_id, unsigned long long request, const char *png, int width,
                        int height) {
    (void)ctx;
    MediaView *view = media_views_find(view_id);
    if (view == NULL || view->snap_request == 0 || view->snap_state != 0 ||
        (unsigned long long)view->snap_request != request) {
        return;
    }
    char *copy = dup_string(png);
    if (copy == NULL) {
        view->snap_state = 2;
        snprintf(view->snap_error, sizeof(view->snap_error), "out of memory");
        return;
    }
    free(view->snap_png);
    view->snap_png = copy;
    view->snap_width = width;
    view->snap_height = height;
    view->snap_state = 1;
}

/* An over-long line while a snapshot waits fails that snapshot with a
 * message; tg_client resyncs at the next newline. */
static void on_line_dropped(void *ctx, size_t cap) {
    (void)ctx;
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        MediaView *view = media_views_at(i);
        if (view == NULL || view->snap_request == 0 || view->snap_state != 0) continue;
        view->snap_state = 2;
        snprintf(view->snap_error, sizeof(view->snap_error),
                 "snapshot of view %s failed: tg serve sent a line over %zu bytes", view->id, cap);
    }
}

static void on_exit(void *ctx) {
    (void)ctx;
    g_hello = 0;
    g_frames_sent = 0;
    snprintf(g_tg_failure, sizeof(g_tg_failure), "tg serve exited");
    send_notice("tg serve exited");
    close_all_views("tg serve exited");
}

static void tg_hooks_init(TgClientHooks *hooks) {
    memset(hooks, 0, sizeof(*hooks));
    hooks->ctx = NULL;
    hooks->on_hello = on_hello;
    hooks->on_layout = on_layout;
    hooks->on_cell = on_cell;
    hooks->on_frame = on_frame;
    hooks->on_closed = on_closed;
    hooks->on_error = on_error;
    hooks->on_dialog = on_dialog;
    hooks->on_menu = on_menu;
    hooks->on_ladybird = on_ladybird;
    hooks->on_snapshot = on_snapshot;
    hooks->on_line_dropped = on_line_dropped;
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
    if (view == NULL || view->headless) return;
    const cJSON *terminal = cJSON_GetObjectItem(params, "terminal");
    const cJSON *pixels = cJSON_GetObjectItem(params, "pixels");
    const cJSON *caps = cJSON_GetObjectItem(params, "caps");
    view->ready = true;
    view->cols = int_of(params, "cols");
    view->rows = int_of(params, "rows");
    view->focused = bool_of(params, "focused");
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
    if (!view->graphics) {
        /* A graphics:none sink gets no tg serve for a live view, but a
         * snapshot:true call still spawns tg to render the PNG (D18): the
         * block keeps its fallback title, tg's activity is hidden and no
         * frame or ack reaches core. */
        if (!view->wants_snapshot) return;
        view->hidden_activity = true;
    }

    if (g_tg == NULL || !tg_client_running(g_tg)) {
        char err[256];
        if (start_tg_serve(err, sizeof(err)) != 0) {
            char copy[sizeof(view->id)];
            snprintf(copy, sizeof(copy), "%s", view->id);
            const bool headless = view->headless;
            media_views_free(view);
            if (!headless) emit_close(copy, err);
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
    if (view != NULL && view->headless) return;
    /* The pty winsize first (only when the terminal geometry changed), then
     * the resize: tg re-reads /dev/tty for the resize op, so it sees the new
     * size. A block-only resize sends tg the resize alone. */
    apply_pty_winsize();
    if (view == NULL || !view->graphics) return;
    view->cols = int_of(params, "cols");
    view->rows = int_of(params, "rows");
    /* A block never outgrows the terminal: when the terminal narrowed under
     * it, the block (and tg with it) is clamped to the new width. */
    if (view->sized) clamp_cols_to_terminal(&view->cols, &view->rows);
    if (view->opened && g_tg != NULL) tg_client_send_resize(g_tg, view->id, view->cols, view->rows);
}

static void on_media_ack(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    if (view == NULL || view->headless || !view->graphics) return; /* hidden or headless views send no acks */
    if (g_tg == NULL || !tg_client_running(g_tg)) return;
    /* Core sends the frame number it is acking; when it is absent, echo the
     * view's newest frame number verbatim rather than guessing 0. */
    unsigned long long frame = u64_of(params, "frame");
    if (frame == 0) frame = view->frame_no;
    tg_client_send_ack(g_tg, view->id, frame, bool_of(params, "shown"), bool_of(params, "credit"));
}

/* tg's activity values (protocol.rs `activity`): anything else would make tg
 * reject the request, so an unknown value is dropped. */
static int valid_activity(const char *activity) {
    return activity != NULL && (strcmp(activity, "focused") == 0 || strcmp(activity, "visible") == 0 ||
                                strcmp(activity, "background") == 0 || strcmp(activity, "hidden") == 0);
}

/* Core emits activity only on a transition from a visible default and sends
 * media/ready then media/activity in the same pump, so a view that opens
 * off-screen (or less than half in view) sends its activity while tg is still
 * starting and the view's `open` has not gone out. The value is kept on the
 * view either way: an unopened view sends it as its `open`'s activity, an
 * opened one forwards it as an activity op. */
static void on_media_activity(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    const char *activity = str_of(params, "activity");
    if (view == NULL || view->headless || !view->graphics) return;
    if (!valid_activity(activity)) return;
    snprintf(view->activity, sizeof(view->activity), "%s", activity);
    if (!view->opened) return; /* the open carries it */
    if (g_tg == NULL || !tg_client_running(g_tg)) return;
    tg_client_send_activity(g_tg, view->id, activity);
}

static void on_media_refresh(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    if (view == NULL || view->headless || !view->graphics || !view->opened) return;
    if (g_tg == NULL || !tg_client_running(g_tg)) return;
    /* tg resets its `shown` watermark, so the same frame number is published
     * again and forwarded to core (no dedupe, D8). */
    tg_client_send_refresh(g_tg, view->id);
}

static void on_media_credit(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    if (view == NULL || view->headless || !view->graphics || !view->opened) return;
    if (g_tg == NULL || !tg_client_running(g_tg)) return;
    /* tg's `credit` op restores publishing without touching the in-flight
     * frame; core sends it when a view comes back with credits withheld. */
    tg_client_send_credit(g_tg, view->id);
}

static void on_media_close(const cJSON *params) {
    const char *view_id = str_of(params, "view");
    MediaView *view = media_views_find(view_id);
    if (view == NULL) return;
    const char *reason = str_of(params, "reason");
    if (view->opened && g_tg != NULL && tg_client_running(g_tg)) tg_client_send_close(g_tg, view->id);
    char copy[sizeof(view->id)];
    snprintf(copy, sizeof(copy), "%s", view->id);
    media_views_free(view);
    /* A media/close with a reason is core refusing or dropping the view (the
     * 4-view cap, no terminal graphics, a frame too large): report it and
     * forget the view, so a later media_close on it answers "no such view". */
    if (reason != NULL && reason[0] != '\0') send_notice("view %s closed: %s", copy, reason);
}

/* A pointer's action: move, press, release or leave. `action` is the
 * notification's field; tg's own field name `kind` is accepted inside a
 * nested `pointer` object, and a bare action `kind` too. */
static int valid_pointer_action(const char *action) {
    return action != NULL && (strcmp(action, "move") == 0 || strcmp(action, "press") == 0 ||
                              strcmp(action, "release") == 0 || strcmp(action, "leave") == 0);
}

static TgModifiers modifiers_of(const cJSON *obj) {
    TgModifiers mods;
    mods.shift = bool_of(obj, "shift");
    mods.alt = bool_of(obj, "alt");
    mods.ctrl = bool_of(obj, "ctrl");
    mods.meta = bool_of(obj, "meta");
    return mods;
}

/* Core's media/input -> tg's matching input op. Only an opened graphics view
 * has a tg view to send to; a malformed input (unknown kind, missing or
 * wrong-typed field, out-of-range value) is ignored rather than sent, since
 * tg treats a bad op as an error for the whole line. The focus state is kept
 * even before the open goes out, so a dialog/menu that arrives while tg is
 * starting is still noted with the right focus state. */
static void on_media_input(const cJSON *params) {
    MediaView *view = media_views_find(str_of(params, "view"));
    const char *kind = str_of(params, "kind");
    if (view == NULL || kind == NULL || view->headless) return;
    if (strcmp(kind, "focus") == 0) {
        const cJSON *focused = cJSON_GetObjectItem(params, "focused");
        if (!cJSON_IsBool(focused)) return;
        view->focused = cJSON_IsTrue(focused);
        if (view->graphics && view->opened && g_tg != NULL && tg_client_running(g_tg)) {
            tg_client_send_focus(g_tg, view->id, view->focused);
        }
        return;
    }
    if (!view->graphics || !view->opened || g_tg == NULL || !tg_client_running(g_tg)) return;

    if (strcmp(kind, "pointer") == 0 || valid_pointer_action(kind)) {
        const char *action = kind;
        const cJSON *src = params;
        const cJSON *nested = cJSON_GetObjectItem(params, "pointer");
        if (strcmp(kind, "pointer") == 0) {
            action = str_of(params, "action");
            if (action == NULL && cJSON_IsString(nested)) action = nested->valuestring;
            if (action == NULL && cJSON_IsObject(nested)) {
                src = nested;
                action = str_of(nested, "kind");
                if (action == NULL) action = str_of(nested, "action");
            }
        }
        if (!valid_pointer_action(action)) return;
        const cJSON *fallback = src != params ? params : NULL;
        double x = 0.0, y = 0.0;
        if (!number_of_either(src, fallback, "x", &x) || !number_of_either(src, fallback, "y", &y)) return;
        const char *button = str_of_either(src, fallback, "button");
        if (button == NULL) button = "left";
        if (strcmp(button, "left") != 0 && strcmp(button, "middle") != 0 && strcmp(button, "right") != 0) return;
        TgModifiers mods = modifiers_of(src);
        if (fallback != NULL) {
            const TgModifiers outer = modifiers_of(fallback);
            mods.shift |= outer.shift;
            mods.alt |= outer.alt;
            mods.ctrl |= outer.ctrl;
            mods.meta |= outer.meta;
        }
        /* tg reads `button` only for a press or release. */
        const int click = strcmp(action, "press") == 0 || strcmp(action, "release") == 0;
        tg_client_send_pointer(g_tg, view->id, action, click ? button : NULL, x, y, mods);
    } else if (strcmp(kind, "wheel") == 0) {
        double x = 0.0, y = 0.0;
        if (!number_of(params, "x", &x) || !number_of(params, "y", &y)) return;
        double dx = 0.0, dy = 0.0;
        number_of(params, "dx", &dx);
        number_of(params, "dy", &dy);
        const TgModifiers mods = modifiers_of(params);
        /* tg serve passes `shift` through without inverting it, so the plugin
         * flips the vertical direction (positive dy scrolls down) and still
         * sends the shift flag. */
        if (mods.shift) dy = -dy;
        tg_client_send_wheel(g_tg, view->id, x, y, dx, dy, mods);
    } else if (strcmp(kind, "key") == 0) {
        const char *key = str_of(params, "key");
        if (key == NULL) key = str_of(params, "char");
        if (key == NULL) key = str_of(params, "text");
        if (key == NULL || key[0] == '\0') return;
        tg_client_send_key(g_tg, view->id, key, modifiers_of(params));
    } else if (strcmp(kind, "text") == 0) {
        const char *text = str_of(params, "text");
        if (text == NULL || text[0] == '\0') return;
        tg_client_send_text(g_tg, view->id, text);
    } else if (strcmp(kind, "navigate") == 0) {
        const char *url = str_of(params, "url");
        if (url == NULL || url[0] == '\0') return;
        tg_client_send_navigate(g_tg, view->id, url);
    } else if (strcmp(kind, "history") == 0) {
        double delta = 0.0;
        if (!number_of(params, "delta", &delta)) return;
        if (delta > 2147483647.0 || delta < -2147483648.0) return;
        tg_client_send_history(g_tg, view->id, (int)delta);
    } else if (strcmp(kind, "reload") == 0) {
        tg_client_send_reload(g_tg, view->id);
    } else if (strcmp(kind, "stop") == 0) {
        tg_client_send_stop(g_tg, view->id);
    } else if (strcmp(kind, "zoom") == 0) {
        double level = 0.0;
        if (!number_of(params, "level", &level)) return;
        /* tg refuses a level outside 0.3..5.0, so clamp before sending. */
        if (level < 0.3) level = 0.3;
        if (level > 5.0) level = 5.0;
        tg_client_send_zoom(g_tg, view->id, level);
    } else if (strcmp(kind, "dialog") == 0) {
        const cJSON *accept = cJSON_GetObjectItem(params, "accept");
        if (!cJSON_IsBool(accept)) return;
        const int ok = cJSON_IsTrue(accept);
        tg_client_send_dialog(g_tg, view->id, ok, ok ? str_of(params, "text") : NULL);
    } else if (strcmp(kind, "menu") == 0) {
        const cJSON *item = cJSON_GetObjectItem(params, "item");
        if (item == NULL || cJSON_IsNull(item)) {
            tg_client_send_menu(g_tg, view->id, 0, 0);
            return;
        }
        if (!cJSON_IsNumber(item) || !(item->valuedouble >= 0.0) || item->valuedouble > 4294967295.0) return;
        tg_client_send_menu(g_tg, view->id, 1, (unsigned int)item->valuedouble);
    }
    /* Any other kind is not ours: ignored. */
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
    } else if (strcmp(method, "media/credit") == 0) {
        on_media_credit(params);
    } else if (strcmp(method, "media/input") == 0) {
        on_media_input(params);
    } else if (strcmp(method, "media/close") == 0) {
        on_media_close(params);
    }
}

/* --- Input --- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    int skipping;
} LineReader;

static LineReader g_reader;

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
    cJSON_AddStringToObject(result, "description", "Renders web pages, charts and images as media views in the transcript (tgk)");
    cJSON *tools = cJSON_AddArrayToObject(result, "tools");
    if (tools != NULL) {
        static const struct {
            const char *name;
            const char *description;
            const char *primary;
            const char *primary_type;
            const char *primary_desc;
            int open;
        } kTools[] = {
            {"media_chart",
             "Shows an ECharts chart to the user as a view (needs tgk's tg). REQUIRED: your final answer must "
             "contain the embed line from this call's reply (`{\"embed\":\"![title](media:chart-1)\"}`), on a line "
             "of its own. The view is drawn only where the reply embeds it; a view the reply never embeds is "
             "closed when the turn ends. The option lays out in CSS px at the view's CSS viewport, which the "
             "snapshot reply reports as layout.css_width x layout.css_height: the block's cell box in device "
             "pixels divided by tg's scale ratio (2 on a retina terminal, 1 otherwise), and the block can never "
             "be wider than the terminal (a larger width request is clamped, and the reply says so). Size "
             "fixed-geometry parts (a calendar's weeks x cellSize, numeric grid left/right/top/bottom, fixed "
             "positions) to fit that viewport: a warning in the snapshot reply names anything that will clip. "
             "An ECharts formatter cannot be a JavaScript function string (it is not evaluated; use per-item "
             "label objects), and leaving out backgroundColor lets the terminal theme show through. Pass "
             "snapshot: true to also get the rendered chart back as an image and to read the layout; width and "
             "height (pixels, 64 to 4096) size the view's box.",
             "spec", "object", "ECharts option: a JSON object, or a JSON string holding one", 1},
            {"media_web",
             "Shows a web page to the user as a view (needs tgk's tg). REQUIRED: your final answer must contain the "
             "embed line from this call's reply (`{\"embed\":\"![title](media:web-1)\"}`), on a line of its own. The "
             "view is drawn only where the reply embeds it; a view the reply never embeds is closed when the turn "
             "ends. Pass snapshot: true to also get the rendered page back as an image, and width and height "
             "(pixels, 64 to 4096) with it to render the image at that size.",
             "url", "string", "Page URL (http:// or https://)", 1},
            {"media_image",
             "Shows an image file to the user as a view (needs tgk's tg). REQUIRED: your final answer must contain "
             "the embed line from this call's reply (`{\"embed\":\"![title](media:image-1)\"}`), on a line of its "
             "own. The view is drawn only where the reply embeds it; a view the reply never embeds is closed when "
             "the turn ends. Pass snapshot: true to also get the rendered view back as an image, and width and "
             "height (pixels, 64 to 4096) with it to scale the image down to fit that box: it keeps its own aspect "
             "ratio, and tg never upscales, so an image smaller than that stays its own size.",
             "path", "string", "Path to an image file, relative to the working directory or absolute", 1},
            {"media_close",
             "Close a media view opened with media_chart, media_web or media_image; the blocks showing it leave the "
             "transcript.",
             "view", "string", "View id from the open reply, e.g. chart-1", 0},
        };
        for (size_t i = 0; i < sizeof(kTools) / sizeof(kTools[0]); i++) {
            cJSON *tool = cJSON_CreateObject();
            if (tool == NULL) continue;
            cJSON_AddStringToObject(tool, "name", kTools[i].name);
            cJSON_AddStringToObject(tool, "description", kTools[i].description);
            cJSON *params = cJSON_AddArrayToObject(tool, "parameters");
            if (params != NULL) {
                cJSON *primary = cJSON_CreateObject();
                if (primary != NULL) {
                    cJSON_AddStringToObject(primary, "name", kTools[i].primary);
                    cJSON_AddStringToObject(primary, "type", kTools[i].primary_type);
                    cJSON_AddStringToObject(primary, "description", kTools[i].primary_desc);
                    cJSON_AddBoolToObject(primary, "required", 1);
                    cJSON_AddItemToArray(params, primary);
                }
                if (kTools[i].open) {
                    cJSON *title = cJSON_CreateObject();
                    if (title != NULL) {
                        cJSON_AddStringToObject(title, "name", "title");
                        cJSON_AddStringToObject(title, "type", "string");
                        cJSON_AddStringToObject(title, "description", "Block title shown in the transcript (optional)");
                        cJSON_AddBoolToObject(title, "required", 0);
                        cJSON_AddItemToArray(params, title);
                    }
                    cJSON *snapshot = cJSON_CreateObject();
                    if (snapshot != NULL) {
                        cJSON_AddStringToObject(snapshot, "name", "snapshot");
                        cJSON_AddStringToObject(snapshot, "type", "boolean");
                        cJSON_AddStringToObject(snapshot, "description",
                                                "Render the view and return its PNG as an image attachment (waits up "
                                                "to 4 s)");
                        cJSON_AddBoolToObject(snapshot, "required", 0);
                        cJSON_AddItemToArray(params, snapshot);
                    }
                    cJSON *width = cJSON_CreateObject();
                    if (width != NULL) {
                        cJSON_AddStringToObject(width, "name", "width");
                        cJSON_AddStringToObject(width, "type", "integer");
                        cJSON_AddStringToObject(width, "description",
                                                "View width in pixels, 64 to 4096 (optional; needs snapshot: true): "
                                                "sizes the block's box and is clamped to the terminal; a chart or "
                                                "page lays out at the reply's layout.css_width. Without it the "
                                                "height decides: a chart or page keeps the view's default shape, "
                                                "an image its own aspect ratio");
                        cJSON_AddBoolToObject(width, "required", 0);
                        cJSON_AddItemToArray(params, width);
                    }
                    cJSON *height = cJSON_CreateObject();
                    if (height != NULL) {
                        cJSON_AddStringToObject(height, "name", "height");
                        cJSON_AddStringToObject(height, "type", "integer");
                        cJSON_AddStringToObject(height, "description",
                                                "View height in pixels, 64 to 4096 (optional; needs snapshot: true): "
                                                "sizes the block's box and is clamped to the terminal; a chart or "
                                                "page lays out at the reply's layout.css_height. Without it the "
                                                "width decides: a chart or page keeps the view's default shape, "
                                                "an image its own aspect ratio");
                        cJSON_AddBoolToObject(height, "required", 0);
                        cJSON_AddItemToArray(params, height);
                    }
                }
            }
            cJSON_AddItemToArray(tools, tool);
        }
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

/* --- Tool execution --- */

static int handle_line(const char *line);

/* A sized view waits for the `layout` event that decides its box: a chart or
 * web page is settled on the first one, an image once the resize that
 * `size_natural_view()` sent has been laid out. The grace lets a tg that
 * sends no layout at all be snapshotted on the box the view opened with. */
static int snap_box_ready(const MediaView *view) {
    if (view->want_w <= 0 && view->want_h <= 0) return 1; /* nothing to decide */
    if (view->snap_resize_pending) return 0;
    if (view->nat_sized) return 1;
    return view->opened_ms > 0 && now_ms() - view->opened_ms >= SNAP_LAYOUT_GRACE_MS;
}

/* Nested poll for a pending snapshot: tg's stdout and our own stdin (so
 * media/ready, media/close and interrupt are still processed) up to
 * deadline_ms. Returns 0 when the view got its answer or failed, 1 on the
 * deadline, -1 when the plugin must stop (shutdown, EOF or a signal). */
static int snapshot_wait(const char *view_id, int deadline_ms) {
    const long deadline = now_ms() + deadline_ms;
    for (;;) {
        if (g_stop) return -1;
        MediaView *view = media_views_find(view_id);
        if (view == NULL || view->snap_state != 0) return 0;
        if (g_hello && !view->opened && view->ready && (view->graphics || view->wants_snapshot)) {
            send_view_open(view);
        }
        if (view->opened && !view->snap_sent && g_tg != NULL && snap_box_ready(view)) {
            const int width = view->snap_w > 0 ? view->snap_w : SNAPSHOT_WIDTH;
            if (tg_client_send_snapshot(g_tg, view->id, (unsigned long long)view->snap_request, width) == 0) {
                view->snap_sent = true;
            }
        }
        const long left = deadline - now_ms();
        if (left <= 0) return 1;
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
        const int ready = poll(fds, (nfds_t)count, (int)(left < 250 ? left : 250));
        if (ready < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP)) != 0) {
            const int fill = reader_fill(&g_reader);
            for (;;) {
                char *line = reader_next(&g_reader);
                if (line == NULL) break;
                const int keep = line[0] != '\0' ? handle_line(line) : 1;
                free(line);
                if (!keep) return -1;
            }
            if (fill == 0) return -1;
        }
        if (count > 1 && fds[1].revents != 0) tg_client_pump(g_tg);
    }
}

/* What a view's tool reply says about embedding: the reply must carry this
 * line, or the view is closed when the turn ends. */
static const char kEmbedNote[] =
    "Put this line in your final answer, on a line of its own: a view the reply never embeds is closed when the "
    "turn ends.";

/* `![<title>](media:<view>)` for `view_id`. Markdown ends the alt text at the
 * first `](`, so a title carrying that (or a newline) is written with those
 * as spaces instead; an empty title falls back to the view id. */
static void embed_line(char *out, size_t cap, const char *title, const char *view_id) {
    char safe[MEDIA_TITLE_MAX + 1];
    size_t n = 0;
    for (const char *p = title != NULL ? title : ""; *p != '\0' && n < MEDIA_TITLE_MAX; p++) {
        const char c = *p;
        safe[n++] = (c == '[' || c == ']' || c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    }
    safe[n] = '\0';
    snprintf(out, cap, "![%s](media:%s)", safe[0] != '\0' ? safe : view_id, view_id);
}

/* Writes the snapshot (or the held-frame deadline fallback) and sends the
 * tool reply. The PNG comes from the view itself; `close_snap` closes it in
 * tg and forgets it, which a headless view needs and a REPL block (which
 * stays open for the reply to embed) does not. */
static void finish_snapshot(const cJSON *id, const char *view_id, unsigned long long request, int close_snap) {
    MediaView *view = media_views_find(view_id);
    char title[MEDIA_TITLE_MAX + 1];
    title[0] = '\0';
    if (view != NULL && view->title != NULL) snprintf(title, sizeof(title), "%s", view->title);
    char out_path[4096];
    char error[384];
    error[0] = '\0';
    int have_image = 0, width = 0, height = 0;
    const char *b64 = NULL;
    if (view == NULL) {
        snprintf(error, sizeof(error), "%s",
                 g_tg_failure[0] != '\0' ? g_tg_failure : "the view was closed before it could be snapshotted");
    } else if (view->snap_state == 1) {
        b64 = view->snap_png;
    } else if (view->snap_state == 2) {
        snprintf(error, sizeof(error), "%s", view->snap_error[0] != '\0' ? view->snap_error : "the snapshot failed");
    } else if (view->frame_png != NULL) {
        /* Deadline expiry: tg answers a snapshot at settled or at its own 5 s
         * wait, outside core's cap, so fall back to the newest held frame. */
        b64 = view->frame_png;
    } else {
        snprintf(error, sizeof(error),
                 "no snapshot of view %s within %d s and no frame yet; the view is still open, try again", view_id,
                 SNAPSHOT_DEADLINE_MS / 1000);
    }
    if (b64 != NULL) {
        /* width/height are the PNG's own pixels (from its IHDR): tg's
         * snapshot event reports the view's layout size, which is larger
         * whenever the snapshot was rendered below it. */
        if (snapshot_write_b64(g_snap_dir, view_id, (int)request, b64, out_path, sizeof(out_path), &width, &height,
                               error, sizeof(error)) == 0) {
            have_image = 1;
        } else if (error[0] == '\0') {
            snprintf(error, sizeof(error), "could not write the snapshot of view %s", view_id);
        }
    }
    /* The layout the model needs to size its option: the view's cell box,
     * tg's scale factor and the CSS viewport a chart or page lays out at
     * (the box's pixels / the factor). A chart whose fixed geometry cannot
     * fit that viewport, or whose width was clamped to the terminal, gets a
     * one-line warning in the reply. Both are read before the headless close
     * below frees the view. */
    SnapshotLayout layout;
    memset(&layout, 0, sizeof(layout));
    int have_layout = 0;
    char warning[640];
    warning[0] = '\0';
    if (view != NULL) {
        int css_w = 0, css_h = 0;
        view_css_viewport(view, &css_w, &css_h);
        layout.cols = view->cols;
        layout.rows = view->rows;
        layout.ratio = scale_factor();
        layout.css_width = css_w;
        layout.css_height = css_h;
        have_layout = view->cols > 0 && view->rows > 0 && css_w > 0 && css_h > 0;
        if (view->kind != MEDIA_KIND_IMAGE && css_w > 0 && css_h > 0) {
            if (view->want_w > 0 && css_w + 1 < view->want_w) {
                if (view->box_clamped) {
                    snprintf(warning, sizeof(warning),
                             "the requested %d px width was clamped to the terminal (%d cols): the view lays out at "
                             "%d CSS px wide",
                             view->want_w, view->cols, css_w);
                } else {
                    snprintf(warning, sizeof(warning),
                             "the requested %d px width lays out at %d CSS px wide (tg renders %g device px per CSS px)",
                             view->want_w, css_w, layout.ratio);
                }
            }
            if (view->kind == MEDIA_KIND_CHART) {
                char *fit = chart_fit_warning(view->spec, css_w, css_h);
                if (fit != NULL) {
                    const size_t used = strlen(warning);
                    snprintf(warning + used, sizeof(warning) - used, "%s%s", used > 0 ? "; " : "", fit);
                    free(fit);
                }
            }
        }
    }
    if (close_snap && view != NULL) {
        if (g_tg != NULL && tg_client_running(g_tg)) tg_client_send_close(g_tg, view->id);
        media_views_free(view);
    }
    if (have_image) {
        char embed[320];
        const char *embed_arg = NULL;
        const char *note_arg = NULL;
        if (g_repl_mode) {
            embed_line(embed, sizeof(embed), title, view_id);
            embed_arg = embed;
            note_arg = kEmbedNote;
        }
        char *json = snapshot_result_json(view_id, out_path, width, height, have_layout ? &layout : NULL,
                                          warning[0] != '\0' ? warning : NULL, embed_arg, note_arg);
        if (json == NULL) {
            tool_reply(id, 0, "out of memory");
            return;
        }
        tool_reply(id, 1, json);
        free(json);
    } else {
        tool_reply(id, 0, error);
    }
}

static void handle_close_tool(const cJSON *id, const cJSON *args) {
    const char *view_id = str_of(args, "view");
    if (view_id == NULL || view_id[0] == '\0') {
        tool_reply(id, 0, "media_close needs a view");
        return;
    }
    MediaView *view = media_views_find(view_id);
    if (view == NULL) {
        char msg[160];
        snprintf(msg, sizeof(msg), "no such view: %.100s", view_id);
        tool_reply(id, 0, msg);
        return;
    }
    char vid[sizeof(view->id)];
    snprintf(vid, sizeof(vid), "%s", view->id);
    if (view->opened && g_tg != NULL && tg_client_running(g_tg)) tg_client_send_close(g_tg, vid);
    media_views_free(view);
    emit_close(vid, "closed by the model");
    cJSON *res = cJSON_CreateObject();
    if (res == NULL) {
        tool_reply(id, 0, "out of memory");
        return;
    }
    cJSON_AddStringToObject(res, "view", vid);
    cJSON_AddBoolToObject(res, "closed", 1);
    char *text = cJSON_PrintUnformatted(res);
    cJSON_Delete(res);
    tool_reply(id, text != NULL ? 1 : 0, text != NULL ? text : "out of memory");
    free(text);
}

/* A pixel size argument (`width`/`height` on the open tools): 0 when absent,
 * the integer when it is one inside SNAP_MIN_PX..SNAP_MAX_PX, -1 when it is
 * present but not. */
static int size_arg(const cJSON *args, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(args, key);
    if (it == NULL || cJSON_IsNull(it)) return 0;
    if (!cJSON_IsNumber(it)) return -1;
    const double v = it->valuedouble;
    if (!isfinite(v) || v < SNAP_MIN_PX || v > SNAP_MAX_PX) return -1;
    if (v != (double)(int)v) return -1;
    return (int)v;
}

static void handle_open_tool(const cJSON *id, const char *name, const cJSON *args) {
    char err[256];
    err[0] = '\0';
    char *spec = NULL;
    char *title = NULL;
    MediaKind kind;
    if (strcmp(name, "media_chart") == 0) {
        kind = MEDIA_KIND_CHART;
        spec = media_spec_chart(cJSON_GetObjectItem(args, "spec"), err, sizeof(err));
        if (spec != NULL) title = media_title_chart();
    } else if (strcmp(name, "media_web") == 0) {
        const char *url = str_of(args, "url");
        kind = MEDIA_KIND_WEB;
        spec = media_spec_web(url, err, sizeof(err));
        if (spec != NULL) title = media_title_web(url);
    } else {
        const char *path = str_of(args, "path");
        kind = MEDIA_KIND_IMAGE;
        spec = media_spec_image(path, err, sizeof(err));
        if (spec != NULL) title = media_title_image(path);
    }
    const char *given = str_of(args, "title");
    if (spec != NULL && title != NULL && given != NULL && given[0] != '\0') {
        char *custom = media_title_custom(given);
        if (custom != NULL) {
            free(title);
            title = custom;
        }
    }
    if (spec == NULL || title == NULL) {
        free(spec);
        free(title);
        tool_reply(id, 0, err[0] != '\0' ? err : "out of memory");
        return;
    }
    const int snapshot = bool_of(args, "snapshot");
    if (!g_repl_mode && !snapshot) {
        free(spec);
        free(title);
        tool_reply(id, 0, "views need the interactive REPL; pass snapshot: true to render a PNG");
        return;
    }
    const int want_w = size_arg(args, "width");
    const int want_h = size_arg(args, "height");
    if (want_w < 0 || want_h < 0) {
        free(spec);
        free(title);
        tool_reply(id, 0, "width and height must be whole pixels from 64 to 4096");
        return;
    }
    if ((want_w > 0 || want_h > 0) && !snapshot) {
        free(spec);
        free(title);
        tool_reply(id, 0, "width and height size the snapshot image: pass snapshot: true");
        return;
    }
    MediaView *view = media_views_alloc(kind, spec, title);
    if (view == NULL) {
        free(spec);
        free(title);
        tool_reply(id, 0, "all media views are in use; close one with media_close");
        return;
    }
    view->wants_snapshot = snapshot;
    /* A requested pixel size sizes the view itself - the transcript block in
     * the REPL, the snapshot-only view headless - so what the reply embeds
     * and what the snapshot op renders are the same tg view at the same box
     * (clamped to the terminal, which the view cannot outgrow). */
    view->want_w = want_w;
    view->want_h = want_h;

    if (!g_repl_mode) {
        /* Headless (D18): no core block and no media/open at all; tg renders
         * the view on the fixed headless pty and the view is closed once the
         * snapshot is answered. */
        view->headless = true;
        view->ready = true;
        view->graphics = false;
        view->cols = HEADLESS_VIEW_COLS;
        view->rows = HEADLESS_VIEW_ROWS;
        if (g_tg == NULL || !tg_client_running(g_tg)) {
            if (start_tg_serve_headless(err, sizeof(err)) != 0) {
                media_views_free(view);
                tool_reply(id, 0, err);
                return;
            }
        }
    } else {
        emit_open(view);
        if (!snapshot) {
            char embed[320];
            embed_line(embed, sizeof(embed), view->title, view->id);
            cJSON *res = cJSON_CreateObject();
            if (res == NULL) {
                tool_reply(id, 0, "out of memory");
                return;
            }
            cJSON_AddStringToObject(res, "view", view->id);
            cJSON_AddStringToObject(res, "status", "open");
            cJSON_AddStringToObject(res, "embed", embed);
            cJSON_AddStringToObject(res, "note", kEmbedNote);
            char *text = cJSON_PrintUnformatted(res);
            cJSON_Delete(res);
            tool_reply(id, text != NULL ? 1 : 0, text != NULL ? text : "out of memory");
            free(text);
            return;
        }
    }

    char view_id[sizeof(view->id)];
    snprintf(view_id, sizeof(view_id), "%s", view->id);
    const unsigned long long request = ++g_snapshot_request;
    view->snap_request = (int)request;
    view->snap_sent = false;
    view->snap_state = 0;
    g_tg_failure[0] = '\0';
    const int wait_rc = snapshot_wait(view_id, SNAPSHOT_DEADLINE_MS);
    if (wait_rc < 0) return; /* shutting down: handle_shutdown already replied */
    finish_snapshot(id, view_id, request, !g_repl_mode);
}

static void handle_tool(const cJSON *id, const cJSON *params) {
    const char *name = str_of(params, "name");
    const cJSON *args = cJSON_GetObjectItem(params, "arguments");
    if (args != NULL && !cJSON_IsObject(args)) args = NULL;
    const int is_close = name != NULL && strcmp(name, "media_close") == 0;
    const int is_open = name != NULL && (strcmp(name, "media_chart") == 0 || strcmp(name, "media_web") == 0 ||
                                         strcmp(name, "media_image") == 0);
    if (!is_close && !is_open) {
        tool_reply(id, 0, "unknown tool");
        return;
    }
    const char *status = "missing";
    const char *hint = "";
    const int ready = capability(&status, &hint);
    report_capability(status, hint);
    if (!ready) {
        tool_reply(id, 0, hint);
        return;
    }
    if (is_close) {
        handle_close_tool(id, args);
    } else {
        handle_open_tool(id, name, args);
    }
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
    } else if (strcmp(method, "tool/execute") == 0) {
        handle_tool(id, params);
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
    snapshot_prune(g_snap_dir, SNAPSHOT_MAX_AGE_DAYS);

    reader_init(&g_reader);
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
            const int fill = reader_fill(&g_reader);
            for (;;) {
                char *line = reader_next(&g_reader);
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
    reader_free(&g_reader);
    return 0;
}
