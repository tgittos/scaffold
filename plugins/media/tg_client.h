/*
 * tg_client — one `tg serve` child, driven over a pty and pipes.
 *
 * Requests are JSONL lines written to the child's stdin; events are JSONL
 * lines read from its stdout (frame lines carry a base64 PNG, so the line
 * buffer is sized for ~3 MiB). The pty exists only so tg can read the real
 * terminal's cell geometry from /dev/tty (D1): the view's cell budget travels
 * in `open {cols, rows}` and `resize {cols, rows}`, never through the pty.
 *
 * Frames are PNG only (D5): `frames {as:"png", limit:2097152}` is sent once,
 * before the first `open`, and a frame event's `png` field is forwarded to
 * core untouched. There is no shm path anywhere in this plugin.
 */
#ifndef TG_CLIENT_H
#define TG_CLIENT_H

#include <stddef.h>

typedef struct TgClient TgClient;

typedef struct {
    void *ctx;
    void (*on_hello)(void *ctx, const char *protocol, const char *version);
    void (*on_layout)(void *ctx, const char *view, int cols, int rows);
    void (*on_frame)(void *ctx, const char *view, unsigned long long frame, const char *png, int width, int height,
                     int cols, int rows);
    void (*on_closed)(void *ctx, const char *view);
    /* `view` is NULL for an error outside a view. `fatal` is tg's own flag. */
    void (*on_error)(void *ctx, const char *view, const char *message, int fatal);
    void (*on_ladybird)(void *ctx, int ok, const char *message);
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
int tg_client_send_open(TgClient *c, const char *view, const char *spec_json, int cols, int rows);
int tg_client_send_ack(TgClient *c, const char *view, unsigned long long frame, int shown, int credit);
int tg_client_send_resize(TgClient *c, const char *view, int cols, int rows);
int tg_client_send_activity(TgClient *c, const char *view, const char *activity);
int tg_client_send_refresh(TgClient *c, const char *view);
int tg_client_send_close(TgClient *c, const char *view);

/* Close stdin (tg exits 0), wait briefly, SIGKILL, reap. Idempotent. */
void tg_client_stop(TgClient *c);
void tg_client_free(TgClient *c);

#endif
