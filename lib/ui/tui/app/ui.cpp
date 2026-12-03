#include "ui.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unistd.h>

#include "sinks.hpp"
#include "state.hpp"

namespace {

using namespace tui::app;

struct Ui {
    std::mutex mu;
    bool active = false;
    bool json = false;
    bool child = false;
    UiSinkKind kind = UI_SINK_PLAIN;
    AppState state;
    std::unique_ptr<PlainSink> plain;
    bool fallback_line_open = false;  // inactive: the last text delta did not end its line
};

/* Never destroyed: threads still streaming during exit() may call in. */
Ui& ui() {
    static Ui& u = *new Ui;
    return u;
}

int terminal_width() {
    const char* cols = getenv("COLUMNS");
    const int n = cols ? atoi(cols) : 0;
    return n > 0 ? n : 80;
}

std::string str(const char* s) { return s ? s : ""; }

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
        const bool turn_end = std::holds_alternative<ev::TurnEnd>(e);
        /* The same clock as a Root's default scheduler, so tool start times
         * and the view's elapsed seconds agree. */
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch());
        reduce(u.state, std::move(e), now.count());
        u.plain->write(u.state);
        if (turn_end && !u.json && !u.child) {
            fputs(footer_text(u.state.status).c_str(), stderr);
            fflush(stderr);
        }
    } catch (...) {
        if (fallback) fputs(fallback, fallback_to);
    }
}

}  // namespace

extern "C" {

int ui_init(UiSinkKind kind, int json_mode, int child_process) {
    try {
        Ui& u = ui();
        std::lock_guard<std::mutex> lock(u.mu);
        u.json = json_mode != 0;
        u.child = child_process != 0;
        u.state = AppState();
        /* The terminal sink arrives with the UI pump; until then every
         * request is served by the plain sink. */
        (void)kind;
        u.kind = UI_SINK_PLAIN;
        FILE* out = u.json ? stderr : stdout;
        u.plain = std::make_unique<PlainSink>(out, stderr, terminal_width());
        u.active = true;
        return 0;
    } catch (...) {
        return -1;
    }
}

void ui_shutdown(void) {
    try {
        Ui& u = ui();
        std::lock_guard<std::mutex> lock(u.mu);
        fflush(stdout);
        fflush(stderr);
        u.plain.reset();
        u.state = AppState();
        u.active = false;
    } catch (...) {
    }
}

UiSinkKind ui_sink(void) { return ui().kind; }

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

void ui_tool_progress(const char* line) { dispatch(ev::ToolProgress{str(line)}); }

void ui_tool_end(const char* id, const char* name, int ok, const char* result) {
    dispatch(ev::ToolEnd{str(id), str(name), ok != 0, str(result)});
}

void ui_notice(UiLevel level, const char* fmt, ...) {
    if (!fmt) return;
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const Level l = level == UI_ERROR ? Level::Error : level == UI_WARN ? Level::Warn : Level::Info;
    dispatch(ev::Notice{l, buf}, (std::string(buf) + "\n").c_str());
}

void ui_status_model(const char* model, int context_window) {
    dispatch(ev::StatusPatch{.model = str(model), .context_window = context_window});
}

void ui_status_tokens(int prompt_tokens, int completion_tokens) {
    dispatch(ev::StatusPatch{.prompt_tokens = prompt_tokens, .completion_tokens = completion_tokens});
}

void ui_status_last_response(int tokens) { dispatch(ev::StatusPatch{.last_response_tokens = tokens}); }

void ui_status_mode(int mode) { dispatch(ev::StatusPatch{.mode = mode}); }

void ui_status_agents(int count, const char* const* tasks, const int* elapsed_secs) {
    std::vector<std::pair<std::string, int>> agents;
    for (int i = 0; i < count && tasks; i++) agents.emplace_back(str(tasks[i]), elapsed_secs ? elapsed_secs[i] : 0);
    dispatch(ev::StatusPatch{.agents = std::move(agents)});
}

void ui_status_invalidate_context(void) { dispatch(ev::StatusPatch{.invalidate_context = true}); }

void ui_queued(const char* const* pending, int count) {
    std::vector<std::string> q;
    for (int i = 0; i < count && pending; i++) q.push_back(str(pending[i]));
    dispatch(ev::Queued{std::move(q)});
}

void ui_flush(void) {
    fflush(stdout);
    fflush(stderr);
}

}  // extern "C"
