#include "ui.h"

#include <chrono>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <atomic>
#include <mutex>
#include <optional>
#include <poll.h>
#include <thread>
#include <unistd.h>

#include <cJSON.h>

extern "C" {
#include "../../../ipc/pipe_notifier.h"
#include "../../../plugin/plugin_manager.h"
#include "../../slash_commands.h"
#include "../../terminal_width.h"
#include "../../../util/app_home.h"
#include "../../../util/config.h"
#include "../../../util/interrupt.h"
#include "../../../util/log.h"
}
#include "../components/history.hpp"
#include "../components/line_editor.hpp"
#include "../components/select_list.hpp"
#include "../components/table.hpp"
#include "../core/root.hpp"
#include "../media/frame_host.hpp"
#include "../term/raw_mode.hpp"
#include "../testing.hpp"
#include "capture.hpp"
#include "config_bridge.hpp"
#include "sinks.hpp"
#include "state.hpp"
#include "view.hpp"

namespace {

using namespace tui::app;

/* Ctrl+Z on the alternate screen: hand the main screen back, stop, then
 * have the next pump re-enter and repaint. Async-signal-safe calls only. */
volatile sig_atomic_t g_screen_fd = -1;
volatile sig_atomic_t g_resumed = 0;
/* Nonzero while the media frame host had an image on the terminal; the
 * suspend and terminate handlers write the kitty delete-all only then, so a
 * session without a view writes no APC bytes. Updated after every pump. */
volatile sig_atomic_t g_media_images = 0;
struct sigaction g_prev_tstp;
struct sigaction g_prev_term;

/* SIGTERM (herdr, a supervisor, a stuck-tab kill): hand the terminal back
 * before dying, then die by the signal. Without this the shell inherits
 * mouse reporting and prints SGR mouse sequences as text. */
void on_term(int sig) {
    const int saved_errno = errno;
    if (g_screen_fd >= 0) {
        if (g_media_images) (void)!write(g_screen_fd, tui::kDeleteAllImages, sizeof(tui::kDeleteAllImages) - 1);
        (void)!write(g_screen_fd, tui::kFullscreenOff, sizeof(tui::kFullscreenOff) - 1);
        (void)!write(g_screen_fd, tui::kInputModesOff, sizeof(tui::kInputModesOff) - 1);
    }
    sigaction(SIGTERM, &g_prev_term, nullptr);
    errno = saved_errno;
    raise(sig);
}

void on_tstp(int) {
    const int saved_errno = errno;
    if (g_screen_fd >= 0) {
        if (g_media_images) (void)!write(g_screen_fd, tui::kDeleteAllImages, sizeof(tui::kDeleteAllImages) - 1);
        (void)!write(g_screen_fd, tui::kFullscreenOff, sizeof(tui::kFullscreenOff) - 1);
        (void)!write(g_screen_fd, tui::kInputModesOff, sizeof(tui::kInputModesOff) - 1);
    }
    struct sigaction dfl = {}, mine = {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGTSTP, &dfl, &mine);
    sigset_t tstp;
    sigemptyset(&tstp);
    sigaddset(&tstp, SIGTSTP);
    pthread_sigmask(SIG_UNBLOCK, &tstp, nullptr);
    raise(SIGTSTP);  // stops here until SIGCONT
    sigaction(SIGTSTP, &mine, nullptr);
    g_resumed = 1;
    ui_resize_pending();
    errno = saved_errno;
}

void claim_screen_signals(int fd) {
    g_screen_fd = fd;
    g_media_images = 0;
    tui::app::restore_screen_on_crash(fd, &g_media_images);
    struct sigaction sa = {};
    sa.sa_handler = on_tstp;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTSTP, &sa, &g_prev_tstp);
    /* A parent that ignores job control keeps it ignored. */
    if (g_prev_tstp.sa_handler == SIG_IGN) sigaction(SIGTSTP, &g_prev_tstp, nullptr);
    struct sigaction term = {};
    term.sa_handler = on_term;
    sigemptyset(&term.sa_mask);
    term.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &term, &g_prev_term);
    if (g_prev_term.sa_handler == SIG_IGN) sigaction(SIGTERM, &g_prev_term, nullptr);
}

void release_screen_signals() {
    sigaction(SIGTERM, &g_prev_term, nullptr);
    sigaction(SIGTSTP, &g_prev_tstp, nullptr);
    tui::app::restore_screen_on_crash(-1, nullptr);
    g_screen_fd = -1;
    g_media_images = 0;
}

/* The terminal sink: a Root rendering App over the terminal. Only the UI
 * thread (the REPL's loop, or the pump thread in one-shot mode) touches the
 * Root; other threads post events to the store and wake that thread. */
struct Tty {
    std::unique_ptr<tui::TtyBackend> backend;
    std::optional<tui::RawMode> raw;
    std::unique_ptr<tui::Root> root;
    std::unique_ptr<tui::FrameHost> host;  // the media frame host (fullscreen only)
    std::unique_ptr<tui::Store<AppState>> store;
    PipeNotifier wake{-1, -1};
    void (*on_line)(char*) = nullptr;
    void (*on_eof)(void) = nullptr;
    std::thread pump_thread;
    std::atomic<bool> stop{false};
    std::function<void(std::string)> choose;  // the open Choice's callback
    std::function<void()> choose_cancel;      // run when the open Choice is dismissed
    std::string draft;                        // the prompt's text, UI thread only
    bool interactive = true;                  // false: no prompt, choice list or cursor
    bool fullscreen = false;                  // the REPL: the alternate screen, owned by the app

    ~Tty() {
        root.reset();
        if (fullscreen) release_screen_signals();
        if (wake.read_fd >= 0) pipe_notifier_destroy(&wake);
    }
};

struct Ui {
    std::mutex mu;
    bool active = false;
    bool json = false;
    bool child = false;
    UiSinkKind kind = UI_SINK_PLAIN;
    AppState state;
    std::unique_ptr<PlainSink> plain;
    /* Interactive plain sink: media blocks draw their fallback text and the
     * frame host answers media/ready with graphics:"none". No UI loop pumps
     * it, so the media route hook pumps it after every media event. */
    std::unique_ptr<tui::FrameHost> media_plain;
    bool fallback_line_open = false;  // inactive: the last text delta did not end its line
    std::unique_ptr<Tty> tty;
    /* While fd 1 and fd 2 are captured, the UI writes to copies of the
     * originals. */
    std::unique_ptr<FdCapture> capture;
    FILE* out_f = nullptr;
    FILE* err_f = nullptr;
};

/* Never destroyed: threads still streaming during exit() may call in. */
Ui& ui() {
    static Ui& u = *new Ui;
    return u;
}

/* The plugin manager ui_set_plugin_manager() named: the media frame host
 * sends its id-less notifications through it, and the media route answers a
 * plugin whose view has no terminal. Set before ui_init(). */
std::atomic<PluginManager*> g_plugin_manager{nullptr};

void notify_media_line(void* ctx, const char* plugin, const char* line) {
    PluginManager* mgr = static_cast<PluginManager*>(ctx);
    if (mgr != nullptr && plugin != nullptr && line != nullptr) plugin_manager_notify(mgr, plugin, line);
}

/* The frame host's debug sink: its fps lines go to the plugin log module, and
 * only while debug logging is on for it, as `log_write()` itself never checks
 * the level or the module: `--log debug` shows them (`--log-module plugin`
 * narrows the output to this module) and nothing is printed without it. */
void media_debug_log(void* ctx, const char* message) {
    (void)ctx;
    if (message != nullptr && log_enabled(LOG_DEBUG, LOG_MOD_PLUGIN))
        log_write(LOG_DEBUG, LOG_MOD_PLUGIN, "plugin", "media: %s", message);
}

void send_media_line(const char* plugin, const std::string& line) {
    if (PluginManager* mgr = g_plugin_manager.load()) plugin_manager_notify(mgr, plugin, line.c_str());
}

/* --- The media route: plugin to core media lines (docs/plugins.md) --- */

struct MediaFields {
    const cJSON* params = nullptr;
    std::string str(const char* key) const {
        const cJSON* it = cJSON_GetObjectItem(params, key);
        return cJSON_IsString(it) && it->valuestring ? it->valuestring : "";
    }
    int integer(const char* key) const {
        const cJSON* it = cJSON_GetObjectItem(params, key);
        return cJSON_IsNumber(it) ? it->valueint : 0;
    }
    unsigned long long u64(const char* key) const {
        const cJSON* it = cJSON_GetObjectItem(params, key);
        if (!cJSON_IsNumber(it)) return 0;
        const double v = it->valuedouble;
        /* The cast is defined only for [0, 2^64): clamp negative, NaN and
         * out-of-range values instead of converting them. */
        if (!(v > 0.0)) return 0;
        if (v >= 18446744073709551616.0) return ULLONG_MAX;
        return static_cast<unsigned long long>(v);
    }
};

/* The captured prefix of a media line the plugin reader dropped for
 * exceeding its ceiling: the JSON is cut short, so the view and frame are
 * scanned out of the text. The view is closed and its frame acked. */
void route_dropped_media_line(const char* plugin, const char* line) {
    const std::string text(line);
    const size_t at = text.find("\"view\":\"");
    if (at == std::string::npos) return;
    const size_t start = at + 8;
    const size_t end = text.find('"', start);
    if (end == std::string::npos || end == start) return;
    const std::string view = text.substr(start, end - start);
    bool has_frame = false;
    unsigned long long frame = 0;
    const size_t frame_at = text.find("\"frame\":");
    if (frame_at != std::string::npos) {
        size_t i = frame_at + 8;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            frame = frame * 10 + static_cast<unsigned long long>(text[i] - '0');
            has_frame = true;
            i++;
        }
    }
    if (has_frame) send_media_line(plugin, tui::media_ack_line(view, frame, false, true));
    send_media_line(plugin, tui::media_close_line(view, "frame too large"));
    ui_media_close(view.c_str(), "frame too large");
}

void route_media_line(const char* plugin, const char* line, int dropped) {
    if (plugin == nullptr || line == nullptr) return;
    try {
        cJSON* root = cJSON_Parse(line);
        if (root == nullptr) {
            /* Only the reader's captured prefix of an overlong line is cut
             * short by design; any other unparseable line is just dropped. */
            if (dropped) route_dropped_media_line(plugin, line);
            return;
        }
        const cJSON* method = cJSON_GetObjectItem(root, "method");
        const cJSON* params = cJSON_GetObjectItem(root, "params");
        const std::string name = cJSON_IsString(method) && method->valuestring ? method->valuestring : "";
        if (!cJSON_IsObject(params) || name.rfind("media/", 0) != 0) {
            cJSON_Delete(root);
            return;
        }
        const MediaFields f{params};
        const std::string view = f.str("view");
        if (name == "media/open") {
            if (view.empty()) {
                cJSON_Delete(root);
                return;
            }
            if (!ui_media_supported()) {
                /* No terminal for a block: --json, one-shot, a child process. */
                send_media_line(plugin, tui::media_close_line(view, "no terminal graphics"));
                cJSON_Delete(root);
                return;
            }
            ui_media_open(plugin, view.c_str(), f.integer("cols"), f.integer("rows"), f.str("title").c_str(),
                          f.str("kind").c_str());
        } else if (name == "media/layout") {
            if (!view.empty()) ui_media_layout(view.c_str(), f.integer("cols"), f.integer("rows"));
        } else if (name == "media/frame") {
            const std::string transport = f.str("transport");
            const unsigned long long frame = f.u64("frame");
            if (view.empty()) {
                cJSON_Delete(root);
                return;
            }
            if (transport == "png") {
                ui_media_frame_png(view.c_str(), frame, f.str("png").c_str(), f.integer("width"), f.integer("height"),
                                   f.integer("cols"), f.integer("rows"));
            } else {
                /* PNG passthrough is the only transport: any other transport
                 * (e.g. "shm") is acknowledged shown:false, credit:true. */
                ui_media_frame_rejected(view.c_str(), frame);
            }
        } else if (name == "media/close") {
            if (!view.empty()) ui_media_close(view.c_str(), f.str("reason").c_str());
        } else if (name == "media/status") {
            const std::string status = f.str("status");
            if (!status.empty()) ui_media_status(plugin, status.c_str(), f.str("hint").c_str());
        }
        cJSON_Delete(root);
    } catch (...) {
    }
}

/* Interactive plain sink: no UI loop runs the frame host, so each media
 * event pumps it here (theme, media/ready with graphics:"none", acks). */
void pump_plain_media(Ui& u, int64_t now_ms) {
    if (!u.media_plain) return;
    static const tui::MediaGeometrySet kNoGeometry;
    u.media_plain->pump(static_cast<uint64_t>(now_ms), kNoGeometry, tui::theme_default(), tui::CellMetrics{});
    u.media_plain->flush_acks();
}

/* ui_set_interactive()'s hand-off: read by ui_init() before anything can
 * throw and reset there, so the next init starts interactive again. */
int s_interactive = 1;

int terminal_width() {
    const char* cols = getenv("COLUMNS");
    const int n = cols ? atoi(cols) : 0;
    return n > 0 ? n : 80;
}

std::string str(const char* s) { return s ? s : ""; }

FILE* out_stream(const Ui& u) { return u.out_f ? u.out_f : stdout; }
FILE* err_stream(const Ui& u) { return u.err_f ? u.err_f : stderr; }

std::string vformat(const char* fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    const int n = vsnprintf(nullptr, 0, fmt, copy);
    va_end(copy);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    vsnprintf(out.data(), out.size() + 1, fmt, ap);
    return out;
}

/* Reduces one event and writes what it committed. Before ui_init, after
 * ui_shutdown, or on an internal failure, the event's text goes straight to
 * `fallback_to` instead, so output is never lost. */
void dispatch(Event e, const char* fallback = nullptr, FILE* fallback_to = stderr) noexcept {
    try {
        Ui& u = ui();
        std::lock_guard<std::mutex> lock(u.mu);
        if (!u.active) {
            /* Streamed text left on an open line ends with its round, so a
             * reader of raw stdout (a subagent's parent) sees rounds apart. */
            const bool round_over = std::holds_alternative<ev::RoundEnd>(e) || std::holds_alternative<ev::TurnEnd>(e);
            if (round_over && u.fallback_line_open) fputc('\n', stdout);
            if (round_over) u.fallback_line_open = false;
            if (fallback) {
                fputs(fallback, fallback_to);
                if (std::holds_alternative<ev::TextDelta>(e) && *fallback) {
                    u.fallback_line_open = fallback[strlen(fallback) - 1] != '\n';
                }
            }
            return;
        }
        if (u.tty) {
            /* Reduced on the UI thread, with the Root's clock. */
            tui::Scheduler* sched = &u.tty->root->scheduler();
            auto event = std::make_shared<Event>(std::move(e));
            u.tty->store->dispatch([event, sched](AppState& s) { reduce(s, *event, sched->now()); });
            pipe_notifier_send(&u.tty->wake, 'e');
            return;
        }
        const bool turn_end = std::holds_alternative<ev::TurnEnd>(e);
        const bool media_event = std::holds_alternative<ev::MediaOpen>(e) || std::holds_alternative<ev::MediaLayout>(e) ||
                                 std::holds_alternative<ev::MediaFrame>(e) || std::holds_alternative<ev::MediaClose>(e) ||
                                 std::holds_alternative<ev::MediaStatus>(e) ||
                                 std::holds_alternative<ev::MediaFrameRejected>(e);
        /* The same clock as a Root's default scheduler, so tool start times
         * and the view's elapsed seconds agree. */
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch());
        reduce(u.state, std::move(e), now.count());
        u.plain->write(u.state);
        if (media_event) pump_plain_media(u, now.count());
        if (turn_end && !u.json && !u.child) {
            fputs(footer_text(u.state.status).c_str(), err_stream(u));
            fflush(err_stream(u));
        }
    } catch (...) {
        if (fallback) fputs(fallback, fallback_to);
    }
}

void flush_line(std::string& buf, UiStream s) noexcept {
    try {
        if (buf.empty()) return;
        std::string line = std::move(buf) + "\n";
        buf.clear();
        dispatch(ev::Print{s == UI_ERR, line}, line.c_str(), s == UI_ERR ? stderr : stdout);
    } catch (...) {
    }
}

/* Each thread holds its own partial line per stream, so one thread's line
 * is never split by another's; a thread that exits flushes what it left. */
struct LineBuffers {
    std::string out, err;
    ~LineBuffers() {
        flush_line(out, UI_OUT);
        flush_line(err, UI_ERR);
    }
};

std::string& line_buffer(UiStream s) {
    thread_local LineBuffers b;
    return s == UI_ERR ? b.err : b.out;
}

bool wants_tty(UiSinkKind kind) {
    if (!isatty(STDOUT_FILENO)) return false;
    if (kind == UI_SINK_TTY) return true;
    const char* term = getenv("TERM");
    return term != nullptr && *term != '\0' && strcmp(term, "dumb") != 0;
}

/* Runs on the UI thread: close the open list, then hand the value over. */
void close_choice(bool picked, const std::string& value) {
    Tty* tty = ui().tty.get();
    if (!tty || !tty->choose) return;
    std::function<void(std::string)> cb = std::move(tty->choose);
    std::function<void()> cancel = std::move(tty->choose_cancel);
    tty->choose = nullptr;
    tty->choose_cancel = nullptr;
    dispatch(ev::CloseChoice{});
    if (picked) cb(value);
    else if (cancel) cancel();
}

std::vector<tui::SelectItem> slash_completions() {
    std::vector<tui::SelectItem> items;
    SlashCommandInfo infos[MAX_SLASH_COMMANDS];
    const int n = slash_commands_get_infos(infos, MAX_SLASH_COMMANDS);
    for (int i = 0; i < n; i++) items.push_back({.label = infos[i].name, .hint = infos[i].description});
    return items;
}

std::unique_ptr<Tty> open_tty(bool interactive) {
    auto t = std::make_unique<Tty>();
    t->interactive = interactive;
    const char* color = config_get_string("color");
    const tui::TermEnv env{true, getenv("NO_COLOR"), getenv("TERM"), getenv("COLORTERM"), color ? color : ""};
    t->backend = tui::TtyBackend::open(STDOUT_FILENO, tui::detect_style_caps(env));
    if (!t->backend || pipe_notifier_init(&t->wake) != 0) return nullptr;
    const char* theme = config_get_string("theme");
    const char* home = app_home_get();
    tui::RootOptions options;
    /* Only the REPL reads the terminal, so only it can scroll an app-owned
     * transcript; one-shot output stays in the terminal's scrollback. */
    t->fullscreen = interactive;
    if (t->fullscreen) options.mode = tui::Mode::Fullscreen;
    if (theme) options.theme = tui::app::load_theme(theme, home ? home : "");
    t->root = std::make_unique<tui::Root>(*t->backend, std::move(options));
    if (t->fullscreen) {
        /* The media frame host: dormant until a media block opens (its probe,
         * and every escape, wait for the first view). */
        tui::MediaHostConfig cfg;
        cfg.terminal_graphics = true;
        cfg.tmux = getenv("TMUX") != nullptr;
        cfg.remote = getenv("SSH_CONNECTION") != nullptr || getenv("SSH_TTY") != nullptr;
        t->host = std::make_unique<tui::FrameHost>(
            cfg, tui::MediaTransport{.notify = notify_media_line, .ctx = g_plugin_manager.load(), .debug_log = media_debug_log});
        t->root->set_media_host(t->host.get());
    }
    AppState initial;
    initial.media_host = t->host.get();
    t->store = std::make_unique<tui::Store<AppState>>(t->root->scheduler(), std::move(initial));
    if (t->host) {
        /* A click on a block or Esc moves focus: repaint through the store. */
        t->root->set_media_focus_sink([](std::string_view view, bool focused) {
            dispatch(ev::MediaFocus{std::string(view), focused});
        });
    }
    tui::register_text_input_bindings(t->root->keymap());
    tui::register_select_bindings(t->root->keymap());
    tui::app::register_transcript_bindings(t->root->keymap());
    if (const char* keys = config_get_json("keybindings")) tui::app::apply_keybindings(t->root->keymap(), keys);
    /* Submitted lines go to the REPL as malloc'd strings it frees. */
    auto on_submit = [](std::string line) {
        Tty* tty = ui().tty.get();
        if (tty && tty->on_line) tty->on_line(strdup(line.c_str()));
    };
    auto on_change = [](const std::string& text) {
        if (Tty* tty = ui().tty.get()) tty->draft = text;
    };
    auto on_eof = [] {
        Tty* tty = ui().tty.get();
        if (tty && tty->on_eof) tty->on_eof();
    };
    auto on_choose = [](std::string value) { close_choice(true, value); };
    auto on_choose_cancel = [] { close_choice(false, {}); };
    interrupt_set_winch_handler(ui_resize_pending);
    t->root->render(tui::create(App, AppProps{.store = t->store.get(),
                                                           .on_submit = on_submit,
                                                           .on_change = on_change,
                                                           .on_eof = on_eof,
                                                           .on_choose = on_choose,
                                                           .on_choose_cancel = on_choose_cancel,
                                                           .completions = slash_completions(),
                                                           .interactive = interactive,
                                                           .fullscreen = t->fullscreen}));
    if (t->fullscreen) claim_screen_signals(t->backend->fd());
    return t;
}

void pump_tty(Tty& t) {
    char c;
    while (pipe_notifier_recv(&t.wake, &c) == 1) {
    }
    if (g_resumed) {
        g_resumed = 0;
        /* The shell re-cooked the tty while we were stopped; put it back. */
        if (t.raw) t.raw->resume();
        t.root->redraw();
    }
    t.root->pump();
    g_media_images = t.host && t.host->has_terminal_images() ? 1 : 0;
}

/* One-shot mode has no REPL loop, so a thread renders while the turn runs. */
void pump_loop(Tty* t) {
    while (!t->stop.load()) {
        pollfd p{t->wake.read_fd, POLLIN, 0};
        const std::optional<int64_t> due = t->root->next_deadline();
        const int64_t now = t->root->scheduler().now();
        poll(&p, 1, due ? static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(*due - now, 100))) : 100);
        pump_tty(*t);
    }
}

/* Caller holds u.mu. */
int start_capture(Ui& u) {
    if (u.capture) return 0;
    u.capture = FdCapture::start([](bool is_err, std::string lines) {
        const Ui& v = ui();
        dispatch(ev::Print{is_err, lines}, lines.c_str(), is_err ? err_stream(v) : out_stream(v));
    });
    if (!u.capture) return -1;
    u.out_f = fdopen(dup(u.capture->original_out()), "w");
    u.err_f = fdopen(dup(u.capture->original_err()), "w");
    if (u.plain) u.plain->retarget(u.json ? err_stream(u) : out_stream(u), err_stream(u));
    return 0;
}

}  // namespace

extern "C" {

int ui_init(UiSinkKind kind, int json_mode, int child_process) {
    try {
        Ui& u = ui();
        /* Opened before taking the lock: loading the theme and keybindings
         * may raise notices, which dispatch locks too. */
        std::unique_ptr<Tty> tty;
        /* Consumed before anything can throw, so a later init starts interactive. */
        const bool interactive = s_interactive != 0;
        s_interactive = 1;
        if (kind != UI_SINK_PLAIN && !json_mode && !child_process && wants_tty(kind)) tty = open_tty(interactive);
        std::lock_guard<std::mutex> lock(u.mu);
        u.json = json_mode != 0;
        u.child = child_process != 0;
        u.state = AppState();
        u.plain = std::make_unique<PlainSink>(u.json ? err_stream(u) : out_stream(u), err_stream(u), terminal_width());
        u.media_plain.reset();
        u.kind = UI_SINK_PLAIN;
        u.tty = std::move(tty);
        if (u.tty) {
            u.kind = UI_SINK_TTY;
            terminal_set_columns_fd(u.tty->backend->fd());
            start_capture(u);
        } else if (interactive && !u.json && !u.child) {
            /* Interactive plain sink: blocks show their text fallback and the
             * frame host tells each plugin graphics:"none". */
            tui::MediaHostConfig cfg;
            cfg.tmux = getenv("TMUX") != nullptr;
            cfg.remote = getenv("SSH_CONNECTION") != nullptr || getenv("SSH_TTY") != nullptr;
            u.media_plain = std::make_unique<tui::FrameHost>(
                cfg, tui::MediaTransport{.notify = notify_media_line, .ctx = g_plugin_manager.load(), .debug_log = media_debug_log});
            u.state.media_host = u.media_plain.get();
        }
        plugin_manager_set_media_route(route_media_line);
        u.active = true;
        return 0;
    } catch (...) {
        return -1;
    }
}

void ui_set_interactive(int interactive) { s_interactive = interactive != 0 ? 1 : 0; }

void ui_shutdown(void) {
    try {
        Ui& u = ui();
        ui_capture_stop();
        ui_stop_thread();
        if (u.tty) pump_tty(*u.tty);
        std::lock_guard<std::mutex> lock(u.mu);
        terminal_set_columns_fd(-1);
        u.tty.reset();
        u.media_plain.reset();
        plugin_manager_set_media_route(nullptr);
        fflush(stdout);
        fflush(stderr);
        u.plain.reset();
        u.state = AppState();
        u.active = false;
    } catch (...) {
    }
}

UiSinkKind ui_sink(void) { return ui().kind; }

void ui_terminal_metrics(int* cols, int* rows, int* px_w, int* px_h) {
    tui::CellMetrics m{};
    if (Tty* t = ui().tty.get()) m = t->root->metrics();
    if (cols) *cols = m.cols;
    if (rows) *rows = m.rows;
    if (px_w) *px_w = m.px_w;
    if (px_h) *px_h = m.px_h;
}

void ui_set_plugin_manager(struct PluginManager* mgr) { g_plugin_manager.store(mgr); }

int ui_media_supported(void) {
    Ui& u = ui();
    std::lock_guard<std::mutex> lock(u.mu);
    if (!u.active || u.json || u.child) return 0;
    if (const Tty* t = u.tty.get()) return t->fullscreen ? 1 : 0;
    return u.media_plain ? 1 : 0;
}

void ui_media_open(const char* plugin, const char* view, int cols, int rows, const char* title, const char* kind) {
    if (!ui_media_supported() || view == nullptr) return;
    dispatch(ev::MediaOpen{str(plugin), str(view), str(title), str(kind), cols, rows});
}

void ui_media_layout(const char* view, int cols, int rows) {
    if (!ui_media_supported() || view == nullptr) return;
    dispatch(ev::MediaLayout{str(view), cols, rows});
}

void ui_media_frame_png(const char* view, unsigned long long frame, const char* base64, int width, int height,
                        int cols, int rows) {
    if (!ui_media_supported() || view == nullptr) return;
    try {
        ev::MediaFrame e;
        e.view = str(view);
        e.frame = frame;
        e.buffer.base64 = str(base64);
        e.buffer.width = width;
        e.buffer.height = height;
        e.cols = cols;
        e.rows = rows;
        dispatch(std::move(e));
    } catch (...) {
    }
}

void ui_media_frame_rejected(const char* view, unsigned long long frame) {
    if (!ui_media_supported() || view == nullptr) return;
    dispatch(ev::MediaFrameRejected{str(view), frame});
}

void ui_media_close(const char* view, const char* reason) {
    if (!ui_media_supported() || view == nullptr) return;
    dispatch(ev::MediaClose{str(view), str(reason)});
}

void ui_media_status(const char* plugin, const char* status, const char* hint) {
    if (!ui_media_supported() || status == nullptr) return;
    dispatch(ev::MediaStatus{str(plugin), str(status), str(hint)});
}

void ui_media_close_all(const char* reason) {
    std::vector<std::string> ids;
    {
        Ui& u = ui();
        std::lock_guard<std::mutex> lock(u.mu);
        if (!u.active || u.json || u.child) return;
        tui::FrameHost* host = u.tty ? u.tty->host.get() : u.media_plain.get();
        if (host == nullptr) return;
        ids = host->close_all_views(reason != nullptr ? reason : "");
    }
    /* Outside the lock: dispatch() takes it again. The frame host already
     * sent media/close; each event forgets the view (the reply blocks that
     * embedded it stop drawing), and close_view() on an already-closed view
     * is a no-op. */
    for (const std::string& id : ids) dispatch(ev::MediaClose{id, ""});
}

int ui_capture_start(void) {
    try {
        Ui& u = ui();
        std::lock_guard<std::mutex> lock(u.mu);
        return u.active ? start_capture(u) : -1;
    } catch (...) {
        return -1;
    }
}

void ui_capture_stop(void) {
    try {
        Ui& u = ui();
        std::unique_ptr<FdCapture> c;
        {
            std::lock_guard<std::mutex> lock(u.mu);
            c = std::move(u.capture);
        }
        if (!c) return;
        /* Restores the fds and joins the reader, which still dispatches. */
        c.reset();
        std::lock_guard<std::mutex> lock(u.mu);
        if (u.out_f) fclose(u.out_f);
        if (u.err_f) fclose(u.err_f);
        u.out_f = u.err_f = nullptr;
        if (u.plain) u.plain->retarget(u.json ? stderr : stdout, stderr);
    } catch (...) {
    }
}

void ui_turn_start(UiTurnKind kind, const char* user_text) {
    const TurnKind k = kind == UI_TURN_CONTINUE ? TurnKind::Continue : kind == UI_TURN_UNSAVED ? TurnKind::Unsaved : TurnKind::User;
    dispatch(ev::TurnStart{k, str(user_text)});
}

void ui_turn_end(int ok, int cancelled, int context_full, const char* error) {
    dispatch(ev::TurnEnd{ok != 0, cancelled != 0, str(error), context_full != 0}, error);
}

void ui_text_delta(const char* bytes, size_t len) {
    if (!bytes) return;
    const std::string text(bytes, len);
    dispatch(ev::TextDelta{text}, text.c_str(), stdout);
}

void ui_thinking_delta(const char* bytes, size_t len) {
    if (bytes) dispatch(ev::ThinkingDelta{std::string(bytes, len)});
}

void ui_round_end(int input_tokens, int output_tokens) { dispatch(ev::RoundEnd{input_tokens, output_tokens}); }

void ui_tool_start(const char* id, const char* name, const char* args) {
    dispatch(ev::ToolStart{str(id), str(name), str(args)});
}

void ui_tool_progress(const char* id, const char* line) { dispatch(ev::ToolProgress{str(id), str(line)}); }

void ui_tool_end(const char* id, const char* name, int ok, const char* result) {
    dispatch(ev::ToolEnd{str(id), str(name), ok != 0, str(result)});
}

void ui_notice(UiLevel level, const char* fmt, ...) {
    if (!fmt) return;
    va_list ap;
    va_start(ap, fmt);
    const std::string text = vformat(fmt, ap);
    va_end(ap);
    const Level l = level == UI_ERROR ? Level::Error : level == UI_WARN ? Level::Warn : Level::Info;
    dispatch(ev::Notice{l, text}, (text + "\n").c_str());
}

/* Without an active UI (CLI paths before ui_init, tools, tests) output goes
 * straight to the stream, partial lines and prompts included. */
static bool write_through(UiStream s, std::string& buf) {
    if (ui().active) return false;
    FILE* f = s == UI_ERR ? stderr : stdout;
    if (!buf.empty()) {
        fputs(buf.c_str(), f);
        buf.clear();
    }
    return true;
}

void ui_vprintf(UiStream s, const char* fmt, va_list ap) {
    if (!fmt) return;
    try {
        std::string& buf = line_buffer(s);
        if (write_through(s, buf)) {
            vfprintf(s == UI_ERR ? stderr : stdout, fmt, ap);
            return;
        }
        buf += vformat(fmt, ap);
        const size_t nl = buf.rfind('\n');
        if (nl == std::string::npos) return;
        std::string lines = buf.substr(0, nl + 1);
        buf.erase(0, nl + 1);
        dispatch(ev::Print{s == UI_ERR, lines}, lines.c_str(), s == UI_ERR ? stderr : stdout);
    } catch (...) {
    }
}

void ui_printf(UiStream s, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ui_vprintf(s, fmt, ap);
    va_end(ap);
}

void ui_print_flush(UiStream s) {
    std::string& buf = line_buffer(s);
    if (write_through(s, buf)) {
        fflush(s == UI_ERR ? stderr : stdout);
        return;
    }
    flush_line(buf, s);
}

void ui_status_model(const char* model, int context_window) {
    dispatch(ev::StatusPatch{.model = str(model), .context_window = context_window});
}

void ui_status_tokens(int prompt_tokens, int completion_tokens) {
    dispatch(ev::StatusPatch{.prompt_tokens = prompt_tokens, .completion_tokens = completion_tokens});
}

void ui_status_last_response(int tokens) { dispatch(ev::StatusPatch{.last_response_tokens = tokens}); }

void ui_status_mode(int mode) { dispatch(ev::StatusPatch{.mode = mode}); }

void ui_status_agents(int count, const char* const* tasks, const int* elapsed_secs, const int* shell) {
    std::vector<RunningWork> agents;
    for (int i = 0; i < count && tasks; i++)
        agents.push_back({str(tasks[i]), elapsed_secs ? elapsed_secs[i] : 0, shell && shell[i]});
    dispatch(ev::StatusPatch{.agents = std::move(agents)});
}

void ui_status_invalidate_context(void) { dispatch(ev::StatusPatch{.invalidate_context = true}); }

void ui_status_plugins(const char* text) { dispatch(ev::StatusPatch{.plugins = str(text)}); }

void ui_queued(const char* const* pending, int count) {
    std::vector<std::string> q;
    for (int i = 0; i < count && pending; i++) q.push_back(str(pending[i]));
    dispatch(ev::Queued{std::move(q)});
}

void ui_queued_steering(const char* const* pending, int count) {
    std::vector<std::string> q;
    for (int i = 0; i < count && pending; i++) q.push_back(str(pending[i]));
    dispatch(ev::Queued{std::move(q), true});
}

void ui_steered(const char* text) { dispatch(ev::Steered{str(text)}); }

void ui_flush(void) {
    ui_print_flush(UI_OUT);
    ui_print_flush(UI_ERR);
    Tty* t = ui().tty.get();
    if (t && !t->pump_thread.joinable()) pump_tty(*t);
    fflush(stdout);
    fflush(stderr);
}

void ui_tool_stop(const char* id) { dispatch(ev::ToolStop{str(id)}); }

void ui_table(const char* const* headers, int ncols, const char* const* cells, int nrows) {
    if (!headers || ncols <= 0 || (nrows > 0 && !cells)) return;
    try {
        tui::TableProps p;
        for (int c = 0; c < ncols; c++) p.columns.push_back({.header = str(headers[c])});
        for (int r = 0; r < nrows; r++) {
            std::vector<std::string> row;
            for (int c = 0; c < ncols; c++) row.push_back(str(cells[r * ncols + c]));
            p.rows.push_back(std::move(row));
        }
        const std::string text = tui::render_to_string(tui::Table(p), terminal_width()) + "\n";
        dispatch(ev::Table{std::move(p)}, text.c_str(), stdout);
    } catch (...) {
    }
}

int ui_choose(const char* title, const UiChoice* choices, int count, const char* initial,
              void (*on_choose)(const char*, void*), void* ctx) {
    return ui_choose_ex(title, choices, count, initial, on_choose, nullptr, ctx);
}

int ui_choose_ex(const char* title, const UiChoice* choices, int count, const char* initial,
                 void (*on_choose)(const char*, void*), void (*on_cancel)(void*), void* ctx) {
    if (!choices || count <= 0 || !on_choose) return -1;
    try {
        Ui& u = ui();
        Choice c{str(title), {}, str(initial)};
        for (int i = 0; i < count; i++) c.items.push_back({str(choices[i].label), str(choices[i].value), str(choices[i].hint)});
        {
            std::lock_guard<std::mutex> lock(u.mu);
            if (!u.active || !u.tty || !u.tty->interactive) return -1;
            u.tty->choose = [on_choose, ctx](std::string v) { on_choose(v.c_str(), ctx); };
            u.tty->choose_cancel = on_cancel ? std::function<void()>([on_cancel, ctx] { on_cancel(ctx); }) : nullptr;
        }
        dispatch(ev::OpenChoice{std::move(c)});
        return 0;
    } catch (...) {
        return -1;
    }
}

void ui_tool_line(const char* line) {
    if (line) dispatch(ev::ToolLine{line}, (std::string(line) + "\n").c_str(), stdout);
}

int ui_input_fd(void) {
    Tty* t = ui().tty.get();
    return t && t->raw ? STDIN_FILENO : -1;
}

int ui_wake_fd(void) {
    Tty* t = ui().tty.get();
    return t ? t->wake.read_fd : -1;
}

int ui_timeout_ms(void) {
    Tty* t = ui().tty.get();
    if (!t) return -1;
    const std::optional<int64_t> due = t->root->next_deadline();
    if (!due) return -1;
    return static_cast<int>(std::max<int64_t>(0, *due - t->root->scheduler().now()));
}

void ui_pump(int stdin_ready) {
    try {
        Tty* t = ui().tty.get();
        if (!t) return;
        if (stdin_ready) {
            char buf[4096];
            const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
            if (n > 0) t->root->feed_input(std::string_view(buf, static_cast<size_t>(n)));
            else if (n == 0 && t->on_eof) t->on_eof();
        }
        pump_tty(*t);
    } catch (...) {
    }
}

/* Raw mode lasts only while something reads the prompt, so a one-shot run
 * leaves the terminal as it found it. */
void ui_set_line_handler(void (*on_line)(char* line), void (*on_eof)(void)) {
    Tty* t = ui().tty.get();
    if (!t) return;
    t->on_line = on_line;
    t->on_eof = on_eof;
    if (on_line == nullptr) {
        t->raw.reset();
    } else if (!t->raw && isatty(STDIN_FILENO)) {
        if (std::optional<tui::RawMode> raw = tui::RawMode::enter(STDIN_FILENO)) t->raw.emplace(std::move(*raw));
    }
}

/* The prompt keeps its editor state private, so clearing it is the same
 * keystrokes a user would type: start of input, kill to the end. */
void ui_input_clear(void) {
    Tty* t = ui().tty.get();
    if (!t) return;
    if (t->choose) {
        close_choice(false, {});
        pump_tty(*t);
        return;
    }
    t->root->feed_input("\x01\x0b");
    pump_tty(*t);
}

/* Typed as a bracketed paste at the start of the prompt, so the restored
 * text keeps its line breaks and never submits. */
void ui_input_restore(const char* text) {
    try {
        Tty* t = ui().tty.get();
        if (!t || !text || !*text) return;
        const std::string sep = t->draft.empty() ? "" : "\n";
        t->root->feed_input("\x01\x1b[200~" + std::string(text) + sep + "\x1b[201~");
        pump_tty(*t);
    } catch (...) {
    }
}

/* Async-signal-safe: the next pump re-reads the terminal size. */
void ui_resize_pending(void) {
    Tty* t = ui().tty.get();
    if (t) pipe_notifier_send(&t->wake, 'r');
}

int ui_start_thread(void) {
    Tty* t = ui().tty.get();
    if (!t || t->pump_thread.joinable()) return -1;
    t->stop = false;
    t->pump_thread = std::thread(pump_loop, t);
    return 0;
}

void ui_stop_thread(void) {
    Tty* t = ui().tty.get();
    if (!t || !t->pump_thread.joinable()) return;
    t->stop = true;
    pipe_notifier_send(&t->wake, 's');
    t->pump_thread.join();
    pump_tty(*t);
}

int ui_history_load(const char* path) { return path && tui::History::instance().load(path) ? 0 : -1; }

int ui_history_save(const char* path) { return path && tui::History::instance().save(path) ? 0 : -1; }

}  // extern "C"
