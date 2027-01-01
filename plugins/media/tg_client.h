/*
 * tg_client — one `tg serve` child, driven over a pty and pipes.
 *
 * Requests are JSONL lines written to the child's stdin; events are JSONL
 * lines read from its stdout (frame and snapshot lines carry a base64 PNG, so
 * the line buffer is sized for 8 MiB). The pty exists so tg can read the
 * terminal's cell geometry from /dev/tty (D1): the view's cell budget travels
 * in `open {cols, rows}` and `resize {cols, rows}`, never through the pty.
 * A headless session (non-repl snapshot) spawns the child with a fixed
 * geometry instead and never shows its frames.
 *
 * Frames are PNG only (D5): `frames {as:"png", limit:2097152}` is sent once,
 * before the first `open`, and a frame event's `png` field is forwarded to
 * core untouched. There is no shm path anywhere in this plugin.
 *
 * Live views are driven by core's notifications: `media/activity` becomes
 * tg's `activity` op (focused 60, visible 30, background 4, hidden 4 fps),
 * `media/credit` becomes `credit` (restores tg's publish credit without an
 * ack), `media/refresh` becomes `refresh` (resets tg's `shown` so the same
 * frame number is published again after a scroll back into view) and
 * `media/resize` becomes `resize {cols, rows}`. tg's `layout` event is
 * forwarded to core; its `cell` event is only noted in the log because core
 * already owns the pixel geometry.
 *
 * Input: core's `media/input` notifications become tg's input ops with the
 * same field names (`pointer`, `wheel`, `key`, `text`, `focus {focused}`,
 * `navigate {url}`, `history {delta}`, `reload`, `stop`, `zoom {level}`,
 * `dialog {accept, text?}`, `menu {item?}`). The Shift-wheel inversion lives
 * in the plugin: tg serve passes `shift` through without inverting, so a
 * wheel with `shift` set has its `dy` sign flipped here.
 *
 * Incoming tg events with no core surface (`hover`, `page`, `title`, `url`,
 * `loading`, `console`, `notice`, `selection`, `clipboard`, `theme`,
 * `loaded`, `drawn`, `rendered`, `settled`, `poster`) are only noted in the
 * log: there is no `media/event` to core. `error` becomes a one-line notice
 * and a fatal one also closes the view (tg `close` and `media/close`);
 * `dialog` and `menu` are answered by the plugin's hooks
 * (`on_dialog`/`on_menu`), which dismiss them so a page cannot block.
 */
#ifndef TG_CLIENT_H
#define TG_CLIENT_H

#include <stddef.h>

typedef struct TgClient TgClient;

/* Held modifier keys for a pointer/wheel/key op; false fields are omitted. */
typedef struct {
    int shift;
    int alt;
    int ctrl;
    int meta;
} TgModifiers;

typedef struct {
    void *ctx;
    /* `cell_w`/`cell_h` are the cell's pixels from the hello event (0 when it
     * reported none); tg lays every view out on that cell grid. `ratio` is
     * tg's scale factor, the device pixels it renders a CSS pixel at (0 when
     * it reported none): a view's CSS viewport is its pixel box / ratio. */
    void (*on_hello)(void *ctx, const char *protocol, const char *version, int cell_w, int cell_h, double ratio);
    /* A `layout` event: the view's cell box, its pixel box, and the content's
     * own pixels from tg's `natural` object (0 when tg reported none: charts
     * and web pages fill the box, an image is fitted into it). */
    void (*on_layout)(void *ctx, const char *view, int cols, int rows, int width, int height, int nat_w, int nat_h);
    /* A `cell` event: tg re-read its tty on a resize and its cell size
     * changed. `width`/`height` are the new cell's pixels (0 when unreported)
     * and `ratio` the new scale factor (0 when unreported). */
    void (*on_cell)(void *ctx, int cell_w, int cell_h, double ratio);
    void (*on_frame)(void *ctx, const char *view, unsigned long long frame, const char *png, int width, int height,
                     int cols, int rows);
    void (*on_closed)(void *ctx, const char *view);
    /* `view` is NULL for an error outside a view. `fatal` is tg's own flag. */
    void (*on_error)(void *ctx, const char *view, const char *message, int fatal);
    void (*on_ladybird)(void *ctx, int ok, const char *message);
    /* A `snapshot` event: tg's answer to a snapshot op. `request` is the op's
     * request id, echoed back; `width`/`height` are the source picture's
     * pixels, not the PNG's. */
    void (*on_snapshot)(void *ctx, const char *view, unsigned long long request, const char *png, int width,
                        int height);
    /* A page `dialog` or select `menu` event. The hook answers it (the
     * plugin cancels/dismisses both so the page cannot block); `default_text`
     * is the dialog's suggested answer or NULL, `items` the menu's item
     * count. Without a hook the client cancels/dismisses it itself. */
    void (*on_dialog)(void *ctx, const char *view, const char *kind, const char *message, const char *default_text);
    void (*on_menu)(void *ctx, const char *view, int items);
    /* A line over the client's line cap was dropped; reading resyncs at the
     * next newline. `cap` is the cap in bytes. */
    void (*on_line_dropped)(void *ctx, size_t cap);
    /* The child ended: its stdout reached EOF or it could not be written to. */
    void (*on_exit)(void *ctx);
} TgClientHooks;

/* `tg_path` is the resolved `tg` executable, `cache_dir` the poster cache to
 * pass as --cache, `log_path` where the child's stderr is appended. */
TgClient *tg_client_new(const char *tg_path, const char *cache_dir, const char *log_path, const TgClientHooks *hooks);

/* Spawn `tg serve` on a pty sized to the terminal geometry (cells and cell
 * pixels; either may be 0 when unreported, which makes tg use its fallback
 * cell). 0 on success, -1 with `err` set. */
int tg_client_start(TgClient *c, int term_cols, int term_rows, int cw, int ch, char *err, size_t errlen);

int tg_client_running(const TgClient *c);
int tg_client_fd(const TgClient *c);

/* Read what is available and dispatch the complete lines. */
void tg_client_pump(TgClient *c);

/* Set the pty slave's winsize (a terminal resize). */
void tg_client_resize_pty(TgClient *c, int cols, int rows, int cw, int ch);

/* Requests. Each returns 0 when written, -1 when the child is gone. */
int tg_client_send_theme(TgClient *c, const char *scheme, const char *background, int motion);
int tg_client_send_frames_png(TgClient *c, long limit);
/* `activity` is tg's activity for the new view (one of focused, visible,
 * background or hidden; the plugin validates it); NULL means "visible". */
int tg_client_send_open(TgClient *c, const char *view, const char *spec_json, int cols, int rows,
                        const char *activity);
int tg_client_send_ack(TgClient *c, const char *view, unsigned long long frame, int shown, int credit);
/* tg's `credit` op: re-enable publishing for `view` without acknowledging a
 * frame (core sends `media/credit` when a view comes back into view with credits
 * withheld while it was hidden). */
int tg_client_send_credit(TgClient *c, const char *view);
int tg_client_send_resize(TgClient *c, const char *view, int cols, int rows);
int tg_client_send_activity(TgClient *c, const char *view, const char *activity);
int tg_client_send_refresh(TgClient *c, const char *view);
int tg_client_send_close(TgClient *c, const char *view);
/* Ask for a snapshot of `view`; the answer is a `snapshot` event carrying
 * `request` back. `width` is what the plugin asks tg to render at (tg clamps
 * 64..4096 and never upscales). */
int tg_client_send_snapshot(TgClient *c, const char *view, unsigned long long request, int width);

/* Input and page ops. Each returns 0 when written, -1 when the child is
 * gone. `button` is "left", "middle" or "right" (NULL omits it, which tg
 * reads as left); `kind` is "move", "press", "release" or "leave". */
int tg_client_send_pointer(TgClient *c, const char *view, const char *kind, const char *button, double x,
                           double y, TgModifiers mods);
/* `x`/`y` are view cells; `dx`/`dy` are wheel cell deltas where a positive
 * `dy` scrolls down. Callers invert `dy` for a Shift-wheel first. */
int tg_client_send_wheel(TgClient *c, const char *view, double x, double y, double dx, double dy,
                         TgModifiers mods);
int tg_client_send_key(TgClient *c, const char *view, const char *key, TgModifiers mods);
int tg_client_send_text(TgClient *c, const char *view, const char *text);
int tg_client_send_focus(TgClient *c, const char *view, int focused);
int tg_client_send_navigate(TgClient *c, const char *view, const char *url);
int tg_client_send_history(TgClient *c, const char *view, int delta);
int tg_client_send_reload(TgClient *c, const char *view);
int tg_client_send_stop(TgClient *c, const char *view);
/* tg rejects a level outside 0.3..5.0; the caller clamps it first. */
int tg_client_send_zoom(TgClient *c, const char *view, double level);
/* Answer a page dialog: accept false cancels it; text is only sent with
 * accept, and an absent text accepts with tg's empty answer. */
int tg_client_send_dialog(TgClient *c, const char *view, int accept, const char *text);
/* Answer a select menu: has_item false dismisses it (no `item` field). */
int tg_client_send_menu(TgClient *c, const char *view, int has_item, unsigned int item);

/* Append one line to the client's log file (the plugin's notes share
 * tg-serve.log with tg's stderr). */
void tg_client_log(TgClient *c, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));

/* Close stdin (tg exits 0), wait briefly, SIGKILL, reap. Idempotent. */
void tg_client_stop(TgClient *c);
void tg_client_free(TgClient *c);

#endif
