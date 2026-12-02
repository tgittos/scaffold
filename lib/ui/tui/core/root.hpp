#pragma once

#include <optional>

#include "../render/fullscreen_renderer.hpp"
#include "../render/inline_renderer.hpp"
#include "../term/backend.hpp"
#include "hooks.hpp"

namespace tui {

enum class Mode { Inline, Fullscreen };

struct RootOptions {
    Mode mode = Mode::Inline;
    Theme theme = theme_default();
    Clock clock;  // monotonic ms; defaults to steady_clock
};

/* Drives one element tree onto a backend: each pump drains posted work and
 * due timers, re-renders, lays out, paints, writes one frame and then runs
 * effects. Destruction restores the terminal. */
class Root {
public:
    Root(Backend& backend, RootOptions options);
    ~Root();
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;

    void render(Element e);
    Scheduler& scheduler() { return sched_; }
    void pump();
    void resize(Size s);
    std::optional<int64_t> next_deadline() const { return sched_.next_deadline(); }
    Tree& tree() { return tree_; }

private:
    void frame();
    CellBuffer commit_statics(int width);

    Backend& backend_;
    RootOptions options_;
    Scheduler sched_;
    Tree tree_;
    InlineRenderer inline_;
    FullscreenRenderer fullscreen_;
    Size size_;
    bool needs_frame_ = true;
    bool entered_ = false;
};

}  // namespace tui
