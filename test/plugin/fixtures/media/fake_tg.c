/*
 * fake_tg — a stand-in for tgk's `tg` binary, enough of `tg serve` for the
 * media plugin tests (protocol 1.3, PNG frames).
 *
 * It models the behaviour the plugin depends on:
 *   - `tg --version` prints "Version: 0.2.0" and exits 0.
 *   - `tg serve [--cache=DIR] [--scale=N]` reads its controlling terminal
 *     (/dev/tty) for the pty winsize, computes the cell size and ratio the way
 *     tg does (cell = floor(pixels / cells), ratio = 2 when the cell is at
 *     least 23 px tall unless --scale is given; 16x34 with no ctty), emits
 *     hello/theme/ladybird, then reads JSONL ops on stdin and writes JSONL
 *     events on stdout.
 *   - open -> layout, a PNG frame and a poster event; resize -> re-reads the
 *     tty and emits cell + layout; close -> closed; a second theme op -> theme
 *     event. The poster proves the plugin ignores posters for the model's
 *     image.
 *   - refresh -> republishes the view's last frame with the same frame number
 *     (tg's refresh resets `shown`, so the same sequence is published again);
 *     activity, ack, credit and refresh are logged verbatim with their exact
 *     field names, like every other received op.
 *   - snapshot -> a snapshot event carrying `view`, `request` (echoed) and the
 *     base64 of a tiny 8x6 PNG, with `width`/`height` set to the source
 *     picture's pixels (1024x768) — not the PNG's. FAKE_TG_NO_SNAPSHOT=1 in
 *     the environment keeps it silent, and FAKE_TG_NO_FRAME=1 suppresses the
 *     frame an open would emit (so a test can exercise the no-frame deadline).
 *     FAKE_TG_SNAPSHOT_NON_PNG=1 sends bytes that are not a PNG in the `png`
 *     field instead (so a test can check the plugin refuses such a payload).
 *     The frame is a generated 1200x12 RGBA PNG (fake_png.h): wide enough and
 *     large enough that its base64 line is over the plugin's 64 KiB
 *     TG_LINE_START, so the line-buffer growth path carries it. FAKE_TG_FRAME=
 *     WxH in the environment picks another size (the tests ask for one whose
 *     base64 is over the plugin's 4 MiB line cap).
 *     FAKE_TG_HELLO_DELAY_MS=N sleeps N milliseconds before the startup
 *     events, so a test can deliver core notifications to the plugin while
 *     tg has not said hello yet (the pid, winsize and args files are written
 *     before the sleep).
 *
 *   - A `navigate` op whose `url` is `fake:<name>` makes fake_tg emit the tg
 *     event(s) of that name for the op's view, so a test can drive the plugin's
 *     event handling through an ordinary `media/input` navigate: `page` (the
 *     `page` title/url/loading/back events plus the raw `title`/`url`/
 *     `loading` names), `hover`, `console`, `notice`, `selection`, `clipboard`,
 *     `dialog` (confirm), `menu` (two items), `error` (non-fatal) and `fatal`
 *     (an error with `fatal:true`). The plugin's answers (`dialog`, `menu`) are
 *     logged like every other received op.
 *
 * Every received op is logged verbatim and parsed to $FAKE_TG_LOG; the startup
 * winsize is written to $FAKE_TG_ARGS_FILE and the pid to $FAKE_TG_PID_FILE.
 * The rlimits it inherited (raised by the plugin before spawning it) are
 * logged too, with -1 standing for unlimited.
 *
 * Exits 0 on stdin EOF or SIGTERM.
 */
#include <cJSON.h>
#include "test/plugin/fixtures/media/fake_png.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>

/* The fixture's own op-line cap (independent of the plugin's 8 MiB event
 * reader): an op line longer than this is dropped up to its newline rather
 * than growing the buffer without bound. */
#define FAKE_TG_LINE_CAP (4u * 1024u * 1024u)

/* The PNG frame: its base64 and the size it was generated at. */
typedef struct {
    const char *b64;
    size_t width, height;
} Frame;

typedef struct {
    int cols, rows, xpixel, ypixel;
    int cell_w, cell_h;
    double ratio;
} Geom;

/* The last frame published per view, so a `refresh` op can republish it with
 * the same frame number the way tg does. */
typedef struct {
    char id[64];
    unsigned long long frame;
    int cols, rows;
} ViewFrame;

#define FAKE_TG_VIEWS 8
static ViewFrame g_views[FAKE_TG_VIEWS];

static volatile sig_atomic_t g_stop;
static int g_scale_set;
static double g_scale;

static void on_stop(int signo) {
    (void)signo;
    g_stop = 1;
}

/* --- Log and event output --- */

static void log_entry(cJSON *entry) {
    if (entry == NULL) return;
    const char *path = getenv("FAKE_TG_LOG");
    if (path == NULL || path[0] == '\0') {
        cJSON_Delete(entry);
        return;
    }
    char *text = cJSON_PrintUnformatted(entry);
    cJSON_Delete(entry);
    if (text == NULL) return;
    FILE *f = fopen(path, "a");
    if (f != NULL) {
        fputs(text, f);
        fputc('\n', f);
        fclose(f);
    }
    free(text);
}

static void emit_json(cJSON *event) {
    if (event == NULL) return;
    char *text = cJSON_PrintUnformatted(event);
    cJSON_Delete(event);
    if (text == NULL) return;
    fputs(text, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    free(text);
}

static char *base64_encode(const unsigned char *data, size_t len) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t out_len = ((len + 2) / 3) * 4;
    char *out = malloc(out_len + 1);
    if (out == NULL) return NULL;
    size_t i = 0, o = 0;
    while (i + 3 <= len) {
        const unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i + 1] << 8) | data[i + 2];
        out[o++] = table[(v >> 18) & 63];
        out[o++] = table[(v >> 12) & 63];
        out[o++] = table[(v >> 6) & 63];
        out[o++] = table[v & 63];
        i += 3;
    }
    if (len - i == 1) {
        const unsigned v = (unsigned)data[i] << 16;
        out[o++] = table[(v >> 18) & 63];
        out[o++] = table[(v >> 12) & 63];
        out[o++] = '=';
        out[o++] = '=';
    } else if (len - i == 2) {
        const unsigned v = ((unsigned)data[i] << 16) | ((unsigned)data[i + 1] << 8);
        out[o++] = table[(v >> 18) & 63];
        out[o++] = table[(v >> 12) & 63];
        out[o++] = table[(v >> 6) & 63];
        out[o++] = '=';
    }
    out[o] = '\0';
    return out;
}

/* --- Geometry --- */

static Geom compute_geom(void) {
    Geom g;
    memset(&g, 0, sizeof(g));
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    int fd = open("/dev/tty", O_RDWR | O_NOCTTY);
    if (fd < 0) fd = open("/dev/tty", O_RDONLY | O_NOCTTY);
    if (fd >= 0) {
        if (ioctl(fd, TIOCGWINSZ, &ws) == 0) {
            g.cols = ws.ws_col;
            g.rows = ws.ws_row;
            g.xpixel = ws.ws_xpixel;
            g.ypixel = ws.ws_ypixel;
        }
        close(fd);
    }
    if (g.cols > 0 && g.rows > 0 && g.xpixel > 0 && g.ypixel > 0) {
        g.cell_w = g.xpixel / g.cols;
        g.cell_h = g.ypixel / g.rows;
    } else {
        /* No controlling terminal, or zero pixel fields: tg's fallback cell. */
        g.cell_w = 16;
        g.cell_h = 34;
    }
    if (g.cell_w < 1) g.cell_w = 1;
    if (g.cell_h < 1) g.cell_h = 1;
    g.ratio = g_scale_set ? g_scale : (g.cell_h >= 23 ? 2.0 : 1.0);
    return g;
}

static void log_winsize(const Geom *g, const char *from) {
    cJSON *e = cJSON_CreateObject();
    if (e == NULL) return;
    cJSON_AddStringToObject(e, "type", "winsize");
    cJSON_AddStringToObject(e, "from", from);
    cJSON_AddNumberToObject(e, "cols", g->cols);
    cJSON_AddNumberToObject(e, "rows", g->rows);
    cJSON_AddNumberToObject(e, "xpixel", g->xpixel);
    cJSON_AddNumberToObject(e, "ypixel", g->ypixel);
    cJSON_AddNumberToObject(e, "cell_width", g->cell_w);
    cJSON_AddNumberToObject(e, "cell_height", g->cell_h);
    cJSON_AddNumberToObject(e, "ratio", g->ratio);
    log_entry(e);
}

static void write_args_file(const Geom *g) {
    const char *path = getenv("FAKE_TG_ARGS_FILE");
    if (path == NULL || path[0] == '\0') return;
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) return;
    cJSON_AddNumberToObject(o, "ws_col", g->cols);
    cJSON_AddNumberToObject(o, "ws_row", g->rows);
    cJSON_AddNumberToObject(o, "ws_xpixel", g->xpixel);
    cJSON_AddNumberToObject(o, "ws_ypixel", g->ypixel);
    char *text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (text == NULL) return;
    FILE *f = fopen(path, "w");
    if (f != NULL) {
        fputs(text, f);
        fflush(f);
        fclose(f);
    }
    free(text);
}

static long long limit_value(rlim_t v) {
    if (v == RLIM_INFINITY) return -1;
    return (long long)v;
}

static void log_limits(void) {
    struct rlimit cpu = {0, 0}, as = {0, 0}, fsize = {0, 0};
    const int ok_cpu = getrlimit(RLIMIT_CPU, &cpu) == 0;
    const int ok_as = getrlimit(RLIMIT_AS, &as) == 0;
    const int ok_fsize = getrlimit(RLIMIT_FSIZE, &fsize) == 0;
    cJSON *e = cJSON_CreateObject();
    if (e == NULL) return;
    cJSON_AddStringToObject(e, "type", "limits");
    cJSON_AddNumberToObject(e, "cpu_soft", ok_cpu ? (double)limit_value(cpu.rlim_cur) : -2);
    cJSON_AddNumberToObject(e, "cpu_hard", ok_cpu ? (double)limit_value(cpu.rlim_max) : -2);
    cJSON_AddNumberToObject(e, "as_soft", ok_as ? (double)limit_value(as.rlim_cur) : -2);
    cJSON_AddNumberToObject(e, "as_hard", ok_as ? (double)limit_value(as.rlim_max) : -2);
    cJSON_AddNumberToObject(e, "fsize_soft", ok_fsize ? (double)limit_value(fsize.rlim_cur) : -2);
    cJSON_AddNumberToObject(e, "fsize_hard", ok_fsize ? (double)limit_value(fsize.rlim_max) : -2);
    log_entry(e);
}

static void write_pid_file(void) {
    const char *path = getenv("FAKE_TG_PID_FILE");
    if (path == NULL || path[0] == '\0') return;
    FILE *f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f, "%d\n", (int)getpid());
    fflush(f);
    fclose(f);
}

/* Notes in the log that an op line was over the cap and thrown away. */
static void log_dropped_line(void) {
    cJSON *e = cJSON_CreateObject();
    if (e == NULL) return;
    cJSON_AddStringToObject(e, "type", "drop");
    cJSON_AddNumberToObject(e, "cap", (double)FAKE_TG_LINE_CAP);
    log_entry(e);
}

/* --- Events --- */

static cJSON *hello_event(const Geom *g) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return NULL;
    cJSON_AddStringToObject(ev, "event", "hello");
    cJSON_AddStringToObject(ev, "protocol", "1.3");
    cJSON_AddStringToObject(ev, "version", "0.2.0");
    cJSON *cell = cJSON_AddObjectToObject(ev, "cell");
    if (cell != NULL) {
        cJSON_AddNumberToObject(cell, "width", g->cell_w);
        cJSON_AddNumberToObject(cell, "height", g->cell_h);
    }
    cJSON_AddNumberToObject(ev, "ratio", g->ratio);
    cJSON_AddBoolToObject(ev, "p3", 0);
    return ev;
}

static void emit_startup(const Geom *g) {
    cJSON *hello = hello_event(g);
    if (hello != NULL) {
        cJSON *entry = cJSON_CreateObject();
        if (entry != NULL) {
            cJSON_AddStringToObject(entry, "type", "hello");
            cJSON_AddItemToObject(entry, "event", cJSON_Duplicate(hello, 1));
            log_entry(entry);
        }
        emit_json(hello);
    }

    cJSON *theme = cJSON_CreateObject();
    if (theme != NULL) {
        cJSON_AddStringToObject(theme, "event", "theme");
        cJSON_AddStringToObject(theme, "scheme", "dark");
        cJSON_AddStringToObject(theme, "background", "#1e1e1e");
        cJSON_AddStringToObject(theme, "foreground", "#e6e6e6");
        cJSON_AddStringToObject(theme, "source", "guess");
        emit_json(theme);
    }

    cJSON *ladybird = cJSON_CreateObject();
    if (ladybird != NULL) {
        cJSON_AddStringToObject(ladybird, "event", "ladybird");
        cJSON_AddBoolToObject(ladybird, "ok", 1);
        emit_json(ladybird);
    }
}

/* A `layout` event. `nat_w`/`nat_h` are the content's own pixels (tg's
 * `natural`, which an image view reports and a chart or web page does not);
 * 0 leaves the object out, as tg does. */
static void emit_layout_natural(const char *view, int cols, int rows, int nat_w, int nat_h) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "layout");
    cJSON_AddStringToObject(ev, "view", view != NULL ? view : "");
    cJSON_AddNumberToObject(ev, "cols", cols);
    cJSON_AddNumberToObject(ev, "rows", rows);
    const Geom g = compute_geom();
    cJSON_AddNumberToObject(ev, "width", cols * g.cell_w);
    cJSON_AddNumberToObject(ev, "height", rows * g.cell_h);
    if (nat_w > 0 && nat_h > 0) {
        cJSON *natural = cJSON_AddObjectToObject(ev, "natural");
        if (natural != NULL) {
            cJSON_AddNumberToObject(natural, "width", nat_w);
            cJSON_AddNumberToObject(natural, "height", nat_h);
        }
    }
    emit_json(ev);
}

static void emit_layout(const char *view, int cols, int rows) {
    emit_layout_natural(view, cols, rows, 0, 0);
}

static void emit_cell(const Geom *g) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "cell");
    cJSON *cell = cJSON_AddObjectToObject(ev, "cell");
    if (cell != NULL) {
        cJSON_AddNumberToObject(cell, "width", g->cell_w);
        cJSON_AddNumberToObject(cell, "height", g->cell_h);
    }
    cJSON_AddNumberToObject(ev, "ratio", g->ratio);
    emit_json(ev);
}

static void emit_frame(const char *view, unsigned long long frame, int cols, int rows, const Frame *png) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "frame");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddNumberToObject(ev, "frame", (double)frame);
    /* PNG only, no "format" key — the PNG transport shape. */
    cJSON_AddStringToObject(ev, "png", png->b64);
    cJSON_AddNumberToObject(ev, "width", (double)png->width);
    cJSON_AddNumberToObject(ev, "height", (double)png->height);
    cJSON_AddNumberToObject(ev, "cols", cols);
    cJSON_AddNumberToObject(ev, "rows", rows);
    emit_json(ev);
}

static void emit_closed(const char *view) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "closed");
    cJSON_AddStringToObject(ev, "view", view != NULL ? view : "");
    emit_json(ev);
}

static void emit_poster(const char *view, const char *b64, int width, int height) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "poster");
    cJSON_AddStringToObject(ev, "view", view != NULL ? view : "");
    cJSON_AddStringToObject(ev, "png", b64);
    cJSON_AddNumberToObject(ev, "width", width);
    cJSON_AddNumberToObject(ev, "height", height);
    emit_json(ev);
}

static void emit_snapshot(const char *view, unsigned long long request, const char *b64, int width, int height) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "snapshot");
    cJSON_AddStringToObject(ev, "view", view != NULL ? view : "");
    cJSON_AddNumberToObject(ev, "request", (double)request);
    cJSON_AddStringToObject(ev, "png", b64);
    cJSON_AddNumberToObject(ev, "width", width);
    cJSON_AddNumberToObject(ev, "height", height);
    emit_json(ev);
}

static void emit_theme_event(const char *scheme, const char *background) {
    cJSON *ev = cJSON_CreateObject();
    if (ev == NULL) return;
    cJSON_AddStringToObject(ev, "event", "theme");
    cJSON_AddStringToObject(ev, "scheme", scheme);
    cJSON_AddStringToObject(ev, "background", background);
    cJSON_AddStringToObject(ev, "foreground", "#e6e6e6");
    cJSON_AddStringToObject(ev, "source", "client");
    emit_json(ev);
}

/* --- Ops --- */

static const char *json_string(const cJSON *obj, const char *key, const char *fallback) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(it) && it->valuestring != NULL ? it->valuestring : fallback;
}

static int json_int(const cJSON *obj, const char *key, int fallback) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return fallback;
    const int v = (int)it->valuedouble;
    return v > 0 ? v : fallback;
}

static ViewFrame *view_slot(const char *id, int create) {
    for (int i = 0; i < FAKE_TG_VIEWS; i++) {
        if (g_views[i].id[0] != '\0' && strcmp(g_views[i].id, id) == 0) return &g_views[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < FAKE_TG_VIEWS; i++) {
        if (g_views[i].id[0] != '\0') continue;
        snprintf(g_views[i].id, sizeof(g_views[i].id), "%s", id);
        return &g_views[i];
    }
    return NULL;
}

/* --- Fake page events (a navigate op to `fake:<name>`) --- */

static void emit_fake_page(const char *view) {
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "page");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddStringToObject(ev, "title", "Fake title");
    emit_json(ev);

    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "page");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddStringToObject(ev, "url", "https://example.test/page");
    emit_json(ev);

    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "page");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddBoolToObject(ev, "loading", 0);
    emit_json(ev);

    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "page");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddBoolToObject(ev, "back", 0);
    cJSON_AddBoolToObject(ev, "forward", 1);
    emit_json(ev);

    /* The raw event names tg does not use (its page fields cover them) still
     * arrive as log-only events. */
    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "title");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddStringToObject(ev, "title", "Raw title");
    emit_json(ev);

    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "url");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddStringToObject(ev, "url", "https://example.test/raw");
    emit_json(ev);

    ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "event", "loading");
    cJSON_AddStringToObject(ev, "view", view);
    cJSON_AddBoolToObject(ev, "loading", 0);
    emit_json(ev);
}

static void emit_fake_events(const char *view, const char *what) {
    cJSON *ev;
    if (strcmp(what, "page") == 0) {
        emit_fake_page(view);
    } else if (strcmp(what, "hover") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "hover");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "link", "https://example.test/link");
        emit_json(ev);
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "hover");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "tooltip", "Fake tooltip");
        emit_json(ev);
    } else if (strcmp(what, "console") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "console");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "level", "error");
        cJSON_AddStringToObject(ev, "text", "fake console error");
        emit_json(ev);
    } else if (strcmp(what, "notice") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "notice");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "text", "fake notice");
        emit_json(ev);
    } else if (strcmp(what, "selection") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "selection");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "text", "fake selection");
        emit_json(ev);
    } else if (strcmp(what, "clipboard") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "clipboard");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "text", "fake clipboard");
        emit_json(ev);
    } else if (strcmp(what, "dialog") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "dialog");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "kind", "confirm");
        cJSON_AddStringToObject(ev, "message", "Save changes?");
        cJSON_AddStringToObject(ev, "default", "yes");
        emit_json(ev);
    } else if (strcmp(what, "menu") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "menu");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON *items = cJSON_AddArrayToObject(ev, "items");
        cJSON *item = cJSON_CreateObject();
        if (item != NULL) {
            cJSON_AddNumberToObject(item, "id", 1);
            cJSON_AddStringToObject(item, "label", "Back");
            cJSON_AddBoolToObject(item, "selected", 0);
            cJSON_AddBoolToObject(item, "enabled", 1);
            cJSON_AddNullToObject(item, "group");
            cJSON_AddItemToArray(items, item);
        }
        item = cJSON_CreateObject();
        if (item != NULL) {
            cJSON_AddNumberToObject(item, "id", 2);
            cJSON_AddStringToObject(item, "label", "Reload");
            cJSON_AddBoolToObject(item, "selected", 0);
            cJSON_AddBoolToObject(item, "enabled", 1);
            cJSON_AddNullToObject(item, "group");
            cJSON_AddItemToArray(items, item);
        }
        emit_json(ev);
    } else if (strcmp(what, "error") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "error");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "message", "fake error");
        cJSON_AddBoolToObject(ev, "fatal", 0);
        emit_json(ev);
    } else if (strcmp(what, "fatal") == 0) {
        ev = cJSON_CreateObject();
        cJSON_AddStringToObject(ev, "event", "error");
        cJSON_AddStringToObject(ev, "view", view);
        cJSON_AddStringToObject(ev, "message", "fake fatal error");
        cJSON_AddBoolToObject(ev, "fatal", 1);
        cJSON_AddStringToObject(ev, "cause", "content");
        emit_json(ev);
    }
}

static void handle_line(const char *line, Geom *geom, int *theme_ops, unsigned long long *frame_no,
                        const Frame *png, const char *snap_b64) {
    cJSON *parsed = cJSON_Parse(line);
    cJSON *entry = cJSON_CreateObject();
    if (entry != NULL) {
        cJSON_AddStringToObject(entry, "type", "recv");
        cJSON_AddStringToObject(entry, "raw", line);
        if (parsed != NULL) cJSON_AddItemToObject(entry, "parsed", cJSON_Duplicate(parsed, 1));
        log_entry(entry);
    }
    if (parsed == NULL) return;
    const cJSON *op_item = cJSON_GetObjectItem(parsed, "op");
    const char *op = cJSON_IsString(op_item) ? op_item->valuestring : NULL;
    if (op == NULL) {
        cJSON_Delete(parsed);
        return;
    }
    if (strcmp(op, "theme") == 0) {
        (*theme_ops)++;
        /* Like tg: the op changes the resolved colours, so a theme event comes
         * back — but not for the initial op, which matches the startup one. */
        if (*theme_ops >= 2) {
            emit_theme_event(json_string(parsed, "scheme", "dark"), json_string(parsed, "background", "#1e1e1e"));
        }
    } else if (strcmp(op, "open") == 0) {
        const char *view = json_string(parsed, "view", "v1");
        const int cols = json_int(parsed, "cols", 1);
        const int rows = json_int(parsed, "rows", 1);
        /* Like tg, an image view reports the image's own pixels; a chart or
         * web view reports none. */
        const cJSON *spec = cJSON_GetObjectItem(parsed, "spec");
        if (spec != NULL && cJSON_GetObjectItem(spec, "image") != NULL) {
            emit_layout_natural(view, cols, rows, FAKE_IMAGE_NAT_WIDTH, FAKE_IMAGE_NAT_HEIGHT);
        } else {
            emit_layout(view, cols, rows);
        }
        if (getenv("FAKE_TG_NO_FRAME") == NULL) {
            const unsigned long long no = ++(*frame_no);
            emit_frame(view, no, cols, rows, png);
            ViewFrame *slot = view_slot(view, 1);
            if (slot != NULL) {
                slot->frame = no;
                slot->cols = cols;
                slot->rows = rows;
            }
        }
        emit_poster(view, snap_b64, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    } else if (strcmp(op, "refresh") == 0) {
        /* Like tg: refresh resets `shown` (and `failed`), so the same frame
         * number is published again on the next tick. */
        const char *view = json_string(parsed, "view", "v1");
        ViewFrame *slot = view_slot(view, 0);
        if (slot != NULL && slot->frame > 0) emit_frame(view, slot->frame, slot->cols, slot->rows, png);
    } else if (strcmp(op, "resize") == 0) {
        const char *view = json_string(parsed, "view", "v1");
        *geom = compute_geom();
        log_winsize(geom, "resize");
        write_args_file(geom);
        emit_cell(geom);
        const int cols = json_int(parsed, "cols", 1);
        const int rows = json_int(parsed, "rows", 1);
        emit_layout(view, cols, rows);
        ViewFrame *slot = view_slot(view, 0);
        if (slot != NULL) {
            slot->cols = cols;
            slot->rows = rows;
        }
    } else if (strcmp(op, "close") == 0) {
        emit_closed(json_string(parsed, "view", "v1"));
    } else if (strcmp(op, "navigate") == 0) {
        const char *url = json_string(parsed, "url", "");
        if (strncmp(url, "fake:", 5) == 0) emit_fake_events(json_string(parsed, "view", "v1"), url + 5);
    } else if (strcmp(op, "snapshot") == 0) {
        if (getenv("FAKE_TG_NO_SNAPSHOT") == NULL) {
            emit_snapshot(json_string(parsed, "view", "v1"), (unsigned long long)json_int(parsed, "request", 0),
                          snap_b64, FAKE_PNG_SNAPSHOT_SOURCE_WIDTH, FAKE_PNG_SNAPSHOT_SOURCE_HEIGHT);
        }
    }
    /* frames, ack, activity, credit: logged above (with their parsed field
     * names), nothing else to do. */
    cJSON_Delete(parsed);
}

/* The frame size: FAKE_PNG_WIDTH x FAKE_PNG_HEIGHT unless FAKE_TG_FRAME=WxH
 * in the environment says otherwise. */
static void frame_dims(size_t *width, size_t *height) {
    *width = FAKE_PNG_WIDTH;
    *height = FAKE_PNG_HEIGHT;
    const char *spec = getenv("FAKE_TG_FRAME");
    if (spec == NULL) return;
    unsigned long w = 0, h = 0;
    if (sscanf(spec, "%lux%lu", &w, &h) != 2) return;
    if (w < 1 || h < 1 || w > 8192 || h > 8192) return;
    *width = (size_t)w;
    *height = (size_t)h;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("Version: 0.2.0\n");
        fflush(stdout);
        return 0;
    }
    if (argc < 2 || strcmp(argv[1], "serve") != 0) {
        fprintf(stderr, "fake_tg: expected 'serve' or '--version', got '%s'\n", argc >= 2 ? argv[1] : "");
        return 2;
    }
    for (int i = 2; i < argc; i++) {
        if (strncmp(argv[i], "--scale=", 8) == 0) {
            g_scale_set = 1;
            g_scale = atof(argv[i] + 8);
        }
    }
    /* FAKE_TG_SCALE reports this ratio regardless of the cell height, so a
     * test can tell tg's reported ratio from the plugin's cell-height
     * fallback. */
    const char *scale_env = getenv("FAKE_TG_SCALE");
    if (!g_scale_set && scale_env != NULL && scale_env[0] != '\0') {
        g_scale_set = 1;
        g_scale = atof(scale_env);
    }
    signal(SIGTERM, on_stop);
    signal(SIGINT, on_stop);
    signal(SIGPIPE, SIG_IGN);

    write_pid_file();
    log_limits();
    Geom geom = compute_geom();
    log_winsize(&geom, "start");
    write_args_file(&geom);

    /* FAKE_TG_HELLO_DELAY_MS: stall before hello so a test can deliver core
     * notifications while tg is still starting. */
    const char *hello_delay = getenv("FAKE_TG_HELLO_DELAY_MS");
    if (hello_delay != NULL) {
        const long ms = atol(hello_delay);
        if (ms > 0 && ms <= 30000) usleep((useconds_t)(ms * 1000));
    }
    emit_startup(&geom);

    size_t frame_w = 0, frame_h = 0;
    frame_dims(&frame_w, &frame_h);
    const size_t raw_size = fake_png_raw_size(frame_w, frame_h);
    const size_t png_size = fake_png_bytes(frame_w, frame_h);
    unsigned char *raw = malloc(raw_size);
    unsigned char *png = malloc(png_size);
    if (raw == NULL || png == NULL) {
        free(raw);
        free(png);
        return 1;
    }
    fake_png_raw(raw, frame_w, frame_h);
    const size_t built = fake_png_build(png, png_size, raw, frame_w, frame_h);
    free(raw);
    if (built != png_size) return 1;
    char *png_b64 = base64_encode(png, png_size);
    free(png);
    if (png_b64 == NULL) return 1;
    Frame frame = {.b64 = png_b64, .width = frame_w, .height = frame_h};
    const size_t snap_raw_size = fake_png_raw_size(FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    const size_t snap_png_size = fake_png_bytes(FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    unsigned char *snap_raw = malloc(snap_raw_size);
    unsigned char *snap_png = malloc(snap_png_size);
    if (snap_raw == NULL || snap_png == NULL) return 1;
    fake_png_raw(snap_raw, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT);
    if (fake_png_build(snap_png, snap_png_size, snap_raw, FAKE_PNG_SNAPSHOT_WIDTH, FAKE_PNG_SNAPSHOT_HEIGHT) !=
        snap_png_size) {
        return 1;
    }
    free(snap_raw);
    char *snap_b64 = base64_encode(snap_png, snap_png_size);
    free(snap_png);
    if (snap_b64 == NULL) return 1;
    if (getenv("FAKE_TG_SNAPSHOT_NON_PNG") != NULL) {
        /* A `png` field that decodes fine but is not a PNG. */
        static const unsigned char not_png[] = "this is not a png";
        char *bad = base64_encode(not_png, sizeof(not_png) - 1);
        if (bad == NULL) return 1;
        free(snap_b64);
        snap_b64 = bad;
    }
    int theme_ops = 0;
    unsigned long long frame_no = 0;

    size_t cap = 65536, len = 0;
    int skipping = 0;
    char *buf = malloc(cap);
    if (buf == NULL) {
        free(png_b64);
        return 1;
    }
    while (!g_stop) {
        if (!skipping && len + 1 >= cap) {
            if (cap >= FAKE_TG_LINE_CAP) {
                skipping = 1; /* over the cap: drop the rest of the line */
                len = 0;
                buf[0] = '\0';
                log_dropped_line();
            } else {
                size_t next = cap * 2;
                if (next > FAKE_TG_LINE_CAP) next = FAKE_TG_LINE_CAP;
                char *grown = realloc(buf, next);
                if (grown == NULL) break;
                buf = grown;
                cap = next;
            }
        }
        struct pollfd p = {.fd = 0, .events = POLLIN};
        const int pr = poll(&p, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        if ((p.revents & (POLLIN | POLLHUP)) == 0) continue;
        const ssize_t n = read(0, buf + len, cap - len - 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break; /* stdin EOF: exit 0 */
        }
        len += (size_t)n;
        buf[len] = '\0';
        if (skipping) {
            char *nl = memchr(buf, '\n', len);
            if (nl == NULL) {
                len = 0;
                continue;
            }
            skipping = 0;
            const size_t drop = (size_t)(nl - buf) + 1;
            memmove(buf, nl + 1, len - drop);
            len -= drop;
            buf[len] = '\0';
        }
        char *start = buf;
        for (;;) {
            char *nl = memchr(start, '\n', len - (size_t)(start - buf));
            if (nl == NULL) break;
            *nl = '\0';
            size_t l = strlen(start);
            if (l > 0 && start[l - 1] == '\r') start[l - 1] = '\0';
            if (start[0] != '\0') handle_line(start, &geom, &theme_ops, &frame_no, &frame, snap_b64);
            start = nl + 1;
        }
        const size_t consumed = (size_t)(start - buf);
        if (consumed > 0) {
            memmove(buf, start, len - consumed);
            len -= consumed;
            buf[len] = '\0';
        }
    }
    free(buf);
    free(png_b64);
    free(snap_b64);
    return 0;
}
