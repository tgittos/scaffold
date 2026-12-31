#ifndef LIB_UI_TUI_APP_UI_H
#define LIB_UI_TUI_APP_UI_H

/* The C interface to scaffold's terminal UI. Every function may be called
 * from any thread and never throws; on an internal failure the text is
 * written to stderr unformatted. */

#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { UI_SINK_AUTO, UI_SINK_TTY, UI_SINK_PLAIN } UiSinkKind;
typedef enum { UI_TURN_USER, UI_TURN_CONTINUE, UI_TURN_UNSAVED } UiTurnKind;
typedef enum { UI_INFO, UI_WARN, UI_ERROR } UiLevel;
typedef enum { UI_OUT, UI_ERR } UiStream;

/* AUTO picks TTY when stdout is a terminal, TERM is not "dumb", and this is
 * neither JSON mode nor a child process; otherwise PLAIN. In JSON mode the
 * plain sink writes to stderr so stdout stays JSONL. */
int ui_init(UiSinkKind kind, int json_mode, int child_process);
/* Sets whether the terminal sink renders the prompt and its cursor. One-shot
 * runs pass 0: the terminal is never read, so an empty, uneditable prompt is
 * just noise. Must be called before ui_init; consumed and reset there, and
 * only takes effect for the terminal sink. */
void ui_set_interactive(int interactive);
void ui_shutdown(void);
UiSinkKind ui_sink(void);
/* The terminal sink's cell grid and pixel size (0 where the terminal
 * reports no pixel size); all zeros under the plain sink. Any pointer may
 * be NULL. */
void ui_terminal_metrics(int *cols, int *rows, int *px_w, int *px_h);

/* --- Media views -----------------------------------------------------------------
 * Fire-and-forget entry points for media blocks in the transcript. Every one
 * enqueues a media event for the UI thread and returns at once: no out
 * parameters, no geometry, any thread. ui_media_supported() is nonzero when a
 * media block can be shown at all (an active interactive session, not
 * `--json`, not a child process); otherwise the calls do nothing.
 *
 * Locking: every ui_media_* call reads the session's state under the UI lock
 * (the one ui_shutdown() takes before resetting the sink), so any thread may
 * call them. The plugin media route calls them from the plugin reader, which
 * holds that plugin's ipc_lock; that order is safe because no path takes the
 * UI lock and then a plugin lock (the frame host's notifications go through
 * plugin_manager_notify(), which never takes ipc_lock).
 *
 * ui_set_plugin_manager() names the plugin manager the frame host sends its
 * id-less notifications through (plugin_manager_notify). Call it before
 * ui_init(); NULL, the default, sends nothing. */
struct PluginManager;
void ui_set_plugin_manager(struct PluginManager *mgr);
int ui_media_supported(void);
void ui_media_open(const char *plugin, const char *view, int cols, int rows, const char *title, const char *kind);
void ui_media_layout(const char *view, int cols, int rows);
void ui_media_frame_png(const char *view, unsigned long long frame, const char *base64, int width, int height,
                        int cols, int rows);
/* A media/frame whose transport is not "png" (never sent by a plugin that
 * speaks this protocol): acknowledged shown:false, credit:true, no escape. */
void ui_media_frame_rejected(const char *view, unsigned long long frame);
void ui_media_close(const char *view, const char *reason);
void ui_media_status(const char *plugin, const char *status, const char *hint);
/* Closes every live media view: each plugin gets media/close {view, reason},
 * the images are deleted and the blocks leave the transcript. `/clear` calls
 * this so a new session starts with no views. Any thread. */
void ui_media_close_all(const char *reason);

/* Replaces fd 1 and fd 2 with pipes and shows what arrives on them as
 * transcript lines (stderr's as errors), so a stray write from a tool or
 * library cannot corrupt the screen. The terminal sink starts it in ui_init;
 * ui_capture_stop (also run by ui_shutdown) restores both fds. */
int ui_capture_start(void);
void ui_capture_stop(void);

void ui_turn_start(UiTurnKind kind, const char *user_text);
void ui_turn_end(int ok, int cancelled, int context_full, const char *error);
void ui_text_delta(const char *bytes, size_t len);
void ui_thinking_delta(const char *bytes, size_t len);
void ui_round_end(int input_tokens, int output_tokens);
void ui_tool_start(const char *id, const char *name, const char *args);
void ui_tool_progress(const char *id, const char *line);
void ui_tool_end(const char *id, const char *name, int ok, const char *result);
void ui_notice(UiLevel level, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));
void ui_status_model(const char *model, int context_window);
void ui_status_tokens(int prompt_tokens, int completion_tokens);
void ui_status_last_response(int tokens);
void ui_status_mode(int mode);
/* shell[i] nonzero marks entry i as a background shell task; NULL: all subagents. */
void ui_status_agents(int count, const char *const *tasks, const int *elapsed_secs, const int *shell);
void ui_status_invalidate_context(void);
/* Plugin status text shown at the start of the status row; "" clears it. */
void ui_status_plugins(const char *text);
void ui_queued(const char *const *pending, int count);
void ui_queued_steering(const char *const *pending, int count);
void ui_steered(const char *text); /* a user message entering the running turn */
void ui_flush(void); /* writes the calling thread's partial lines and flushes both streams */

/* printf-style output (command views, notices from C). Each thread buffers
 * its own partial line, so concurrent callers never interleave within a
 * line; a partial line is held until its newline or a flush. */
void ui_printf(UiStream s, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));
void ui_vprintf(UiStream s, const char *fmt, va_list ap);
void ui_print_flush(UiStream s); /* before ui_init, writes go straight to the stream */

/* Tool activity driven from the spinner: stop removes a running tool with no
 * transcript line; line appends a formatted result line (SGR allowed) to the
 * turn's tool group. */
void ui_tool_stop(const char *id);
void ui_tool_line(const char *line);

/* Commits a table to the transcript: `cells` holds nrows rows of ncols cells,
 * row by row. Columns shrink and cells wrap to fit the width. */
void ui_table(const char *const *headers, int ncols, const char *const *cells, int nrows);

typedef struct {
    const char *label;
    const char *value;
    const char *hint; /* dim text after the label; NULL for none */
} UiChoice;

/* Shows `choices` under `title` in place of the prompt, the one whose value
 * is `initial` highlighted. Picking one closes the list and runs
 * on_choose(value, ctx) on the UI thread; Esc or Ctrl-C closes it without a
 * call. Without the terminal sink it shows nothing and returns -1, and the
 * caller prints its options instead; a non-interactive terminal sink (one-shot
 * mode) refuses the same way. */
int ui_choose(const char *title, const UiChoice *choices, int count, const char *initial,
              void (*on_choose)(const char *value, void *ctx), void *ctx);

/* ui_choose with a `on_cancel(ctx)` that runs, on the UI thread, when the list is dismissed
 * with Esc or Ctrl-C. Calling it (or ui_choose) while a list is open replaces that list
 * without running its callbacks, and `title` may hold several lines. */
int ui_choose_ex(const char *title, const UiChoice *choices, int count, const char *initial,
                 void (*on_choose)(const char *value, void *ctx), void (*on_cancel)(void *ctx),
                 void *ctx);

/* The terminal sink's event loop, for the REPL's select(): add ui_input_fd()
 * (-1 unless input is a terminal) and ui_wake_fd() to the read set, wait at
 * most ui_timeout_ms() (-1: no timer), then call ui_pump(). All of these are
 * no-ops returning -1 under the plain sink. */
int ui_input_fd(void);
int ui_wake_fd(void);
int ui_timeout_ms(void);
void ui_pump(int stdin_ready);
/* Submitted prompt lines (malloc'd, the handler frees them) and end of
 * input. Installing a handler puts a terminal stdin in raw mode; NULL
 * restores it. */
void ui_set_line_handler(void (*on_line)(char *line), void (*on_eof)(void));
void ui_input_clear(void);
/* Puts text back in the prompt, ahead of whatever is being typed. */
void ui_input_restore(const char *text);
void ui_resize_pending(void); /* async-signal-safe: for SIGWINCH */
/* One-shot runs have no REPL loop: a thread pumps the terminal sink. */
int ui_start_thread(void);
void ui_stop_thread(void);
int ui_history_load(const char *path);
int ui_history_save(const char *path);

#ifdef __cplusplus
}
#endif

#endif
