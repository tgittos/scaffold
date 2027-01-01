#define _GNU_SOURCE 1
#include "tg_client.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cJSON.h>

#include "pty.h"

/* An 8 MiB line cap: a frame is at most a 2 MiB PNG (~2.8 MiB base64), but a
 * snapshot PNG is not bounded by tg's frames limit, so the reader leaves room
 * for a much larger snapshot answer. */
#define TG_LINE_CAP (8u * 1024u * 1024u)
#define TG_LINE_START 65536u

struct TgClient {
    char *tg_path;
    char *cache_dir;
    char *log_path;
    TgClientHooks hooks;
    PtyProcess proc;
    int running;
    char *buf;
    size_t len;
    size_t cap;
    int skipping; /* discarding the rest of an over-long line */
};

/* Core discards the plugin's stderr, so the plugin's own notes are appended
 * to the same log file tg serve's stderr goes to. */
void tg_client_log(TgClient *c, const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (n <= 0 || c == NULL || c->log_path == NULL || c->log_path[0] == '\0') return;
    size_t len = (size_t)n;
    if (len >= sizeof(text) - 1) len = sizeof(text) - 2;
    text[len++] = '\n';
    const int fd = open(c->log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    size_t sent = 0;
    while (sent < len) {
        const ssize_t w = write(fd, text + sent, len - sent);
        if (w > 0) {
            sent += (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        break;
    }
    close(fd);
}

#define log_note tg_client_log

static char *dup_text(const char *text) {
    const size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (out != NULL) memcpy(out, text, len + 1);
    return out;
}

TgClient *tg_client_new(const char *tg_path, const char *cache_dir, const char *log_path, const TgClientHooks *hooks) {
    TgClient *c = calloc(1, sizeof(*c));
    if (c == NULL) return NULL;
    c->tg_path = dup_text(tg_path != NULL ? tg_path : "");
    c->cache_dir = dup_text(cache_dir != NULL ? cache_dir : "");
    c->log_path = dup_text(log_path != NULL ? log_path : "");
    if (hooks != NULL) c->hooks = *hooks;
    c->proc.pid = -1;
    c->proc.master = c->proc.slave = c->proc.req_fd = c->proc.evt_fd = -1;
    c->cap = TG_LINE_START;
    c->buf = malloc(c->cap);
    if (c->tg_path == NULL || c->cache_dir == NULL || c->log_path == NULL || c->buf == NULL) {
        tg_client_free(c);
        return NULL;
    }
    return c;
}

int tg_client_start(TgClient *c, int term_cols, int term_rows, int cw, int ch, char *err, size_t errlen) {
    if (c == NULL) return -1;
    if (c->running) return 0;
    if (c->tg_path[0] == '\0') {
        snprintf(err, errlen, "tg is not on PATH");
        return -1;
    }
    char cache_arg[4096];
    snprintf(cache_arg, sizeof(cache_arg), "--cache=%s", c->cache_dir);
    char *argv[] = {c->tg_path, "serve", cache_arg, NULL};
    if (pty_spawn(&c->proc, c->tg_path, argv, term_cols, term_rows, cw, ch, c->log_path, err, errlen) != 0) {
        return -1;
    }
    const int flags = fcntl(c->proc.evt_fd, F_GETFL, 0);
    if (flags >= 0) fcntl(c->proc.evt_fd, F_SETFL, flags | O_NONBLOCK);
    c->running = 1;
    c->len = 0;
    c->skipping = 0;
    return 0;
}

int tg_client_running(const TgClient *c) { return c != NULL && c->running; }

int tg_client_fd(const TgClient *c) { return tg_client_running(c) ? c->proc.evt_fd : -1; }

void tg_client_resize_pty(TgClient *c, int cols, int rows, int cw, int ch) {
    if (!tg_client_running(c)) return;
    pty_set_winsize(c->proc.slave, cols, rows, cw, ch);
}

static int write_line(TgClient *c, const char *text) {
    if (c == NULL || text == NULL) return -1;
    if (!tg_client_running(c)) return -1;
    size_t len = strlen(text);
    char *line = malloc(len + 2);
    if (line == NULL) return -1;
    memcpy(line, text, len);
    line[len] = '\n';
    size_t sent = 0;
    int rc = 0;
    while (sent < len + 1) {
        const ssize_t n = write(c->proc.req_fd, line + sent, len + 1 - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        rc = -1;
        break;
    }
    free(line);
    if (rc != 0) log_note(c, "media: writing to tg serve failed: %s", strerror(errno));
    return rc;
}

static int send_request(TgClient *c, cJSON *root) {
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == NULL) return -1;
    const int rc = write_line(c, text);
    free(text);
    return rc;
}

static cJSON *op_object(const char *op) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return NULL;
    if (!cJSON_AddStringToObject(root, "op", op)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/* A view op: {"op":op,"view":view,...}. NULL only when out of memory. */
static cJSON *view_op_object(const char *op, const char *view) {
    cJSON *root = op_object(op);
    if (root == NULL) return NULL;
    if (!cJSON_AddStringToObject(root, "view", view)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/* tg reads an absent modifier as false, so only the held ones are sent. */
static void add_modifiers(cJSON *root, TgModifiers mods) {
    if (mods.shift) cJSON_AddBoolToObject(root, "shift", 1);
    if (mods.alt) cJSON_AddBoolToObject(root, "alt", 1);
    if (mods.ctrl) cJSON_AddBoolToObject(root, "ctrl", 1);
    if (mods.meta) cJSON_AddBoolToObject(root, "meta", 1);
}

int tg_client_send_theme(TgClient *c, const char *scheme, const char *background, int motion) {
    cJSON *root = op_object("theme");
    if (root == NULL) return -1;
    /* Every field is explicit: tg stores an absent scheme/background as None,
     * so a partial op would clear the previous value (D17). A non-null
     * background also makes tg infer the scheme from its luminance. */
    if (scheme != NULL && scheme[0] != '\0') cJSON_AddStringToObject(root, "scheme", scheme);
    if (background != NULL && background[0] != '\0') cJSON_AddStringToObject(root, "background", background);
    cJSON_AddBoolToObject(root, "motion", motion ? 1 : 0);
    return send_request(c, root);
}

int tg_client_send_frames_png(TgClient *c, long limit) {
    cJSON *root = op_object("frames");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "as", "png");
    if (limit > 0) cJSON_AddNumberToObject(root, "limit", (double)limit);
    return send_request(c, root);
}

int tg_client_send_open(TgClient *c, const char *view, const char *spec_json, int cols, int rows,
                        const char *activity) {
    cJSON *spec = cJSON_Parse(spec_json);
    if (spec == NULL) return -1;
    cJSON *root = op_object("open");
    if (root == NULL) {
        cJSON_Delete(spec);
        return -1;
    }
    if (!cJSON_AddStringToObject(root, "view", view)) {
        cJSON_Delete(root);
        cJSON_Delete(spec);
        return -1;
    }
    cJSON_AddItemToObject(root, "spec", spec);
    cJSON_AddNumberToObject(root, "cols", cols > 0 ? cols : 1);
    cJSON_AddNumberToObject(root, "rows", rows > 0 ? rows : 1);
    cJSON_AddStringToObject(root, "activity", activity != NULL ? activity : "visible");
    return send_request(c, root);
}

int tg_client_send_ack(TgClient *c, const char *view, unsigned long long frame, int shown, int credit) {
    cJSON *root = op_object("ack");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    cJSON_AddNumberToObject(root, "frame", (double)frame);
    cJSON_AddBoolToObject(root, "shown", shown ? 1 : 0);
    cJSON_AddBoolToObject(root, "credit", credit ? 1 : 0);
    return send_request(c, root);
}

int tg_client_send_credit(TgClient *c, const char *view) {
    cJSON *root = op_object("credit");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    return send_request(c, root);
}

int tg_client_send_resize(TgClient *c, const char *view, int cols, int rows) {
    cJSON *root = op_object("resize");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    cJSON_AddNumberToObject(root, "cols", cols > 0 ? cols : 1);
    cJSON_AddNumberToObject(root, "rows", rows > 0 ? rows : 1);
    return send_request(c, root);
}

int tg_client_send_activity(TgClient *c, const char *view, const char *activity) {
    cJSON *root = op_object("activity");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    cJSON_AddStringToObject(root, "activity", activity);
    return send_request(c, root);
}

int tg_client_send_refresh(TgClient *c, const char *view) {
    cJSON *root = op_object("refresh");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    return send_request(c, root);
}

int tg_client_send_close(TgClient *c, const char *view) {
    cJSON *root = op_object("close");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    return send_request(c, root);
}

int tg_client_send_snapshot(TgClient *c, const char *view, unsigned long long request, int width) {
    cJSON *root = op_object("snapshot");
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "view", view);
    cJSON_AddNumberToObject(root, "request", (double)request);
    cJSON_AddNumberToObject(root, "width", width);
    return send_request(c, root);
}

/* --- Input and page ops --- */

int tg_client_send_pointer(TgClient *c, const char *view, const char *kind, const char *button, double x,
                           double y, TgModifiers mods) {
    cJSON *root = view_op_object("pointer", view);
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "kind", kind);
    if (button != NULL) cJSON_AddStringToObject(root, "button", button);
    cJSON_AddNumberToObject(root, "x", x);
    cJSON_AddNumberToObject(root, "y", y);
    add_modifiers(root, mods);
    return send_request(c, root);
}

int tg_client_send_wheel(TgClient *c, const char *view, double x, double y, double dx, double dy,
                         TgModifiers mods) {
    cJSON *root = view_op_object("wheel", view);
    if (root == NULL) return -1;
    cJSON_AddNumberToObject(root, "x", x);
    cJSON_AddNumberToObject(root, "y", y);
    cJSON_AddNumberToObject(root, "dx", dx);
    cJSON_AddNumberToObject(root, "dy", dy);
    add_modifiers(root, mods);
    return send_request(c, root);
}

int tg_client_send_key(TgClient *c, const char *view, const char *key, TgModifiers mods) {
    cJSON *root = view_op_object("key", view);
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "key", key);
    add_modifiers(root, mods);
    return send_request(c, root);
}

int tg_client_send_text(TgClient *c, const char *view, const char *text) {
    cJSON *root = view_op_object("text", view);
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "text", text);
    return send_request(c, root);
}

int tg_client_send_focus(TgClient *c, const char *view, int focused) {
    cJSON *root = view_op_object("focus", view);
    if (root == NULL) return -1;
    cJSON_AddBoolToObject(root, "focused", focused ? 1 : 0);
    return send_request(c, root);
}

int tg_client_send_navigate(TgClient *c, const char *view, const char *url) {
    cJSON *root = view_op_object("navigate", view);
    if (root == NULL) return -1;
    cJSON_AddStringToObject(root, "url", url);
    return send_request(c, root);
}

int tg_client_send_history(TgClient *c, const char *view, int delta) {
    cJSON *root = view_op_object("history", view);
    if (root == NULL) return -1;
    cJSON_AddNumberToObject(root, "delta", delta);
    return send_request(c, root);
}

int tg_client_send_reload(TgClient *c, const char *view) {
    cJSON *root = view_op_object("reload", view);
    if (root == NULL) return -1;
    return send_request(c, root);
}

int tg_client_send_stop(TgClient *c, const char *view) {
    cJSON *root = view_op_object("stop", view);
    if (root == NULL) return -1;
    return send_request(c, root);
}

int tg_client_send_zoom(TgClient *c, const char *view, double level) {
    cJSON *root = view_op_object("zoom", view);
    if (root == NULL) return -1;
    cJSON_AddNumberToObject(root, "level", level);
    return send_request(c, root);
}

int tg_client_send_dialog(TgClient *c, const char *view, int accept, const char *text) {
    cJSON *root = view_op_object("dialog", view);
    if (root == NULL) return -1;
    cJSON_AddBoolToObject(root, "accept", accept ? 1 : 0);
    if (accept && text != NULL && text[0] != '\0') cJSON_AddStringToObject(root, "text", text);
    return send_request(c, root);
}

int tg_client_send_menu(TgClient *c, const char *view, int has_item, unsigned int item) {
    cJSON *root = view_op_object("menu", view);
    if (root == NULL) return -1;
    if (has_item) cJSON_AddNumberToObject(root, "item", (double)item);
    return send_request(c, root);
}

/* --- Events --- */

static const char *str_field(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(it) && it->valuestring != NULL ? it->valuestring : NULL;
}

static int int_field(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return 0;
    const double v = it->valuedouble;
    if (!(v > 0.0)) return 0;
    if (v >= 2147483647.0) return 2147483647;
    return (int)v;
}

static unsigned long long u64_field(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return 0;
    const double v = it->valuedouble;
    if (!(v > 0.0)) return 0;
    if (v >= 18446744073709551616.0) return 18446744073709551615ULL;
    return (unsigned long long)v;
}

static double double_field(const cJSON *obj, const char *key) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    return cJSON_IsNumber(it) ? it->valuedouble : 0.0;
}

static void handle_event(TgClient *c, const char *line) {
    cJSON *event = cJSON_Parse(line);
    if (event == NULL) {
        log_note(c, "media: tg serve sent an unparseable line");
        return;
    }
    const char *name = str_field(event, "event");
    if (name == NULL) {
        cJSON_Delete(event);
        return;
    }
    if (strcmp(name, "hello") == 0) {
        if (c->hooks.on_hello) {
            const cJSON *cell = cJSON_GetObjectItem(event, "cell");
            c->hooks.on_hello(c->hooks.ctx, str_field(event, "protocol"), str_field(event, "version"),
                              int_field(cell, "width"), int_field(cell, "height"), double_field(event, "ratio"));
        }
    } else if (strcmp(name, "layout") == 0) {
        const char *view = str_field(event, "view");
        if (view != NULL && c->hooks.on_layout) {
            const cJSON *natural = cJSON_GetObjectItem(event, "natural");
            c->hooks.on_layout(c->hooks.ctx, view, int_field(event, "cols"), int_field(event, "rows"),
                               int_field(event, "width"), int_field(event, "height"), int_field(natural, "width"),
                               int_field(natural, "height"));
        }
    } else if (strcmp(name, "cell") == 0) {
        /* tg re-reads its controlling tty on a view resize op and emits `cell`
         * only when the cell size changed. The plugin set the pty winsize, so
         * this is tg confirming the new grid a sized snapshot is boxed on. */
        const cJSON *cell = cJSON_GetObjectItem(event, "cell");
        log_note(c, "media: tg cell %dx%d px ratio %.2f", int_field(cell, "width"), int_field(cell, "height"),
                 double_field(event, "ratio"));
        if (c->hooks.on_cell) c->hooks.on_cell(c->hooks.ctx, int_field(cell, "width"), int_field(cell, "height"),
                                                double_field(event, "ratio"));
    } else if (strcmp(name, "frame") == 0) {
        const char *view = str_field(event, "view");
        const char *png = str_field(event, "png");
        if (view != NULL && png != NULL && c->hooks.on_frame) {
            c->hooks.on_frame(c->hooks.ctx, view, u64_field(event, "frame"), png, int_field(event, "width"),
                              int_field(event, "height"), int_field(event, "cols"), int_field(event, "rows"));
        }
    } else if (strcmp(name, "closed") == 0) {
        const char *view = str_field(event, "view");
        if (view != NULL && c->hooks.on_closed) c->hooks.on_closed(c->hooks.ctx, view);
    } else if (strcmp(name, "error") == 0) {
        const char *view = str_field(event, "view");
        const char *message = str_field(event, "message");
        const cJSON *fatal = cJSON_GetObjectItem(event, "fatal");
        log_note(c, "media: tg error view=%s fatal=%s: %s", view != NULL ? view : "-",
                 cJSON_IsTrue(fatal) ? "true" : "false", message != NULL ? message : "-");
        if (c->hooks.on_error) {
            c->hooks.on_error(c->hooks.ctx, view, message != NULL ? message : "tg serve reported an error",
                              cJSON_IsTrue(fatal));
        }
    } else if (strcmp(name, "ladybird") == 0) {
        const cJSON *ok = cJSON_GetObjectItem(event, "ok");
        if (c->hooks.on_ladybird) {
            c->hooks.on_ladybird(c->hooks.ctx, cJSON_IsTrue(ok), str_field(event, "message"));
        }
    } else if (strcmp(name, "snapshot") == 0) {
        const char *view = str_field(event, "view");
        const char *png = str_field(event, "png");
        if (view != NULL && png != NULL && c->hooks.on_snapshot) {
            c->hooks.on_snapshot(c->hooks.ctx, view, u64_field(event, "request"), png, int_field(event, "width"),
                                 int_field(event, "height"));
        }
    } else if (strcmp(name, "hover") == 0) {
        /* No media/event stream to core: a link or tooltip under the pointer
         * is only noted in the log. */
        const char *link = str_field(event, "link");
        const char *tooltip = str_field(event, "tooltip");
        log_note(c, "media: tg hover view=%s link=%s tooltip=%s", str_field(event, "view") != NULL ? str_field(event, "view") : "-",
                 link != NULL ? link : "-", tooltip != NULL ? tooltip : "-");
    } else if (strcmp(name, "page") == 0) {
        /* tg's page event carries one field per event: title, url, loading,
         * back/forward. Only the log shows it. */
        const char *view = str_field(event, "view");
        const char *title = str_field(event, "title");
        const char *url = str_field(event, "url");
        const cJSON *loading = cJSON_GetObjectItem(event, "loading");
        const char *what = title != NULL ? "title" : url != NULL ? "url" : cJSON_IsBool(loading) ? "loading" : "state";
        if (title != NULL) {
            log_note(c, "media: tg page view=%s title=%s", view != NULL ? view : "-", title);
        } else if (url != NULL) {
            log_note(c, "media: tg page view=%s url=%s", view != NULL ? view : "-", url);
        } else if (cJSON_IsBool(loading)) {
            log_note(c, "media: tg page view=%s loading=%s", view != NULL ? view : "-",
                     cJSON_IsTrue(loading) ? "true" : "false");
        } else {
            const cJSON *back = cJSON_GetObjectItem(event, "back");
            const cJSON *forward = cJSON_GetObjectItem(event, "forward");
            log_note(c, "media: tg page view=%s back=%s forward=%s (%s)", view != NULL ? view : "-",
                     cJSON_IsTrue(back) ? "true" : "false", cJSON_IsTrue(forward) ? "true" : "false", what);
        }
    } else if (strcmp(name, "console") == 0) {
        /* Page console output, including a chart's update/render failure. */
        log_note(c, "media: tg console view=%s %s: %s",
                 str_field(event, "view") != NULL ? str_field(event, "view") : "-",
                 str_field(event, "level") != NULL ? str_field(event, "level") : "-",
                 str_field(event, "text") != NULL ? str_field(event, "text") : "");
    } else if (strcmp(name, "notice") == 0) {
        log_note(c, "media: tg notice view=%s: %s",
                 str_field(event, "view") != NULL ? str_field(event, "view") : "-",
                 str_field(event, "text") != NULL ? str_field(event, "text") : "");
    } else if (strcmp(name, "selection") == 0) {
        log_note(c, "media: tg selection view=%s: %s",
                 str_field(event, "view") != NULL ? str_field(event, "view") : "-",
                 str_field(event, "text") != NULL ? str_field(event, "text") : "");
    } else if (strcmp(name, "clipboard") == 0) {
        log_note(c, "media: tg clipboard view=%s: %s",
                 str_field(event, "view") != NULL ? str_field(event, "view") : "-",
                 str_field(event, "text") != NULL ? str_field(event, "text") : "");
    } else if (strcmp(name, "dialog") == 0) {
        /* A page dialog: scaffold shows none, so it is answered Cancel (by the
         * hook, which owns the reply, or here) so the page cannot block. */
        const char *view = str_field(event, "view");
        const char *kind = str_field(event, "kind");
        const char *message = str_field(event, "message");
        const char *fallback = str_field(event, "default");
        if (view != NULL) {
            if (c->hooks.on_dialog) {
                c->hooks.on_dialog(c->hooks.ctx, view, kind != NULL ? kind : "alert",
                                   message != NULL ? message : "", fallback);
            } else {
                log_note(c, "media: tg dialog view=%s kind=%s message=%s", view, kind != NULL ? kind : "alert",
                         message != NULL ? message : "");
                tg_client_send_dialog(c, view, 0, NULL);
            }
        }
    } else if (strcmp(name, "menu") == 0) {
        /* A select menu: dismissed (no `item`) so the page cannot block. */
        const char *view = str_field(event, "view");
        const cJSON *items = cJSON_GetObjectItem(event, "items");
        const int count = cJSON_IsArray(items) ? cJSON_GetArraySize(items) : 0;
        if (view != NULL) {
            if (c->hooks.on_menu) {
                c->hooks.on_menu(c->hooks.ctx, view, count);
            } else {
                log_note(c, "media: tg menu view=%s items=%d", view, count);
                tg_client_send_menu(c, view, 0, 0);
            }
        }
    } else {
        /* theme, title, url, loading, poster, loaded, drawn, rendered,
         * settled, frozen: nothing core can show (no media/event stream), so
         * they are only noted for the log. A poster is never used for the
         * model's image: tg deletes posters when the view closes (D18). */
        log_note(c, "media: tg serve event %s ignored", name);
    }
    cJSON_Delete(event);
}

static void drain_lines(TgClient *c) {
    /* A hook may stop the client (protocol mismatch), which resets c->len;
     * the lines still to scan are bounded by the length read before them. */
    const size_t total = c->len;
    size_t start = 0;
    for (;;) {
        char *nl = memchr(c->buf + start, '\n', total - start);
        if (nl == NULL) break;
        const size_t line_len = (size_t)(nl - (c->buf + start));
        const size_t next = (size_t)(nl - c->buf) + 1;
        if (c->skipping) {
            c->skipping = 0;
            start = next;
            continue;
        }
        char *line = malloc(line_len + 1);
        if (line != NULL) {
            memcpy(line, c->buf + start, line_len);
            line[line_len] = '\0';
            if (line_len > 0) handle_event(c, line);
            free(line);
        }
        if (!c->running) return;
        start = next;
    }
    if (start > 0) {
        memmove(c->buf, c->buf + start, c->len - start);
        c->len -= start;
    }
}

static void child_gone(TgClient *c) {
    if (!c->running) return;
    c->running = 0;
    pty_terminate(&c->proc);
    if (c->hooks.on_exit) c->hooks.on_exit(c->hooks.ctx);
}

void tg_client_pump(TgClient *c) {
    if (!tg_client_running(c)) return;
    for (;;) {
        if (c->len + 1 >= c->cap) {
            if (c->skipping) {
                /* Still discarding an over-long line: empty the buffer so the
                 * read below has room, and keep scanning for its newline. */
                c->len = 0;
            } else if (c->cap >= TG_LINE_CAP) {
                log_note(c, "media: tg serve sent a line over %u bytes; dropped", (unsigned)TG_LINE_CAP);
                c->skipping = 1;
                c->len = 0;
                if (c->hooks.on_line_dropped) c->hooks.on_line_dropped(c->hooks.ctx, TG_LINE_CAP);
            } else {
                size_t next = c->cap * 2;
                if (next > TG_LINE_CAP) next = TG_LINE_CAP;
                char *grown = realloc(c->buf, next);
                if (grown == NULL) {
                    child_gone(c);
                    return;
                }
                c->buf = grown;
                c->cap = next;
            }
        }
        const size_t room = c->cap - c->len - 1;
        const ssize_t n = read(c->proc.evt_fd, c->buf + c->len, room);
        if (n > 0) {
            c->len += (size_t)n;
            c->buf[c->len] = '\0';
            drain_lines(c);
            if (!c->running) return; /* a hook stopped the client */
            continue;
        }
        if (n == 0) {
            child_gone(c);
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        child_gone(c);
        return;
    }
}

void tg_client_stop(TgClient *c) {
    if (c == NULL) return;
    if (c->running) {
        c->running = 0;
        pty_terminate(&c->proc);
    }
    c->len = 0;
    c->skipping = 0;
}

void tg_client_free(TgClient *c) {
    if (c == NULL) return;
    tg_client_stop(c);
    free(c->tg_path);
    free(c->cache_dir);
    free(c->log_path);
    free(c->buf);
    free(c);
}
