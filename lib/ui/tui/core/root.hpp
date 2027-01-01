#pragma once

#include <functional>
#include <optional>
#include <utility>

#include "../input/decoder.hpp"
#include "../media/frame_host.hpp"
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

/* Drives one element tree onto a backend. In fullscreen, a left-button drag
 * highlights cells and the release copies their text to the clipboard (OSC 52),
 * since mouse reporting stops the terminal from selecting. Each pump drains posted work and due timers, re-renders, lays
 * out, paints, writes one frame and then runs effects. Destruction restores the terminal. */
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
    std::optional<int64_t> next_deadline() const;
    Tree& tree() { return tree_; }
    /* The backend's cell grid and pixel size, read when called. */
    CellMetrics metrics() const { return backend_.metrics(); }
    /* Receives decoded terminal replies (APC strings and DA1 replies);
     * without one they are dropped. */
    using ReplySink = std::function<void(const InputEvent&)>;
    void set_reply_sink(ReplySink sink) { reply_sink_ = std::move(sink); }
    /* The media frame host the fullscreen frames drive: pump(), the overlay's
     * placements inside the sync block, the acks after the write, and the
     * pointer hit test. NULL (the default) leaves media out of the frame. */
    void set_media_host(FrameHost* host);
    /* Told which view gained or lost focus by a click or Esc, so the app can
     * repaint the block's border. */
    using MediaFocusSink = std::function<void(std::string_view view, bool focused)>;
    void set_media_focus_sink(MediaFocusSink sink) { media_focus_ = std::move(sink); }

    /* Terminal input bytes: decoded and dispatched; call pump() to render. */
    void feed_input(std::string_view bytes);
    /* Repaints every cell on the next pump; fullscreen re-enters the
     * alternate screen first, for a terminal that was handed back. */
    void redraw();
    Keymap& keymap() { return tree_.keymap(); }
    FocusManager& focus() { return tree_.focus(); }

private:
    void frame();
    void dispatch_events();
    bool select(const InputEvent& e);
    CellBuffer commit_statics(int width);

    Backend& backend_;
    RootOptions options_;
    Scheduler sched_;
    Tree tree_;
    InlineRenderer inline_;
    FullscreenRenderer fullscreen_;
    Decoder decoder_;
    Size size_;
    bool needs_frame_ = true;
    bool entered_ = false;
    /* Fullscreen text selection, in screen cells: a left-button drag from
     * press_ selects through sel_, and the release copies it. */
    std::optional<Point> press_;
    std::optional<std::pair<Point, Point>> sel_;
    CellBuffer painted_;
    ReplySink reply_sink_;
    FrameHost* media_ = nullptr;
    MediaFocusSink media_focus_;
    std::unique_ptr<FrameHostOverlay> media_overlay_;  // enter/clear/leave delete-all
    MediaGeometrySet media_geometry_;                   // this frame's block rects
};

}  // namespace tui
