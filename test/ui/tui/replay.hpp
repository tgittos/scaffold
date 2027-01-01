#pragma once

#include <string>
#include <string_view>

#include "ui/tui/core/root.hpp"
#include "ui/tui/term/backend.hpp"
#include "vt_screen.hpp"

namespace tui::test {

/* Drives a component tree with scripted input and a fake clock, and reads
 * the result back through the VT screen model. */
class Replay {
public:
    Replay(Element root, Size size, const Theme& theme = theme_default(),
           TermStyleCaps caps = {ColorDepth::Ansi16, true}, Mode mode = Mode::Inline)
        : backend_(size, caps),
          screen_(size.w, size.h),
          root_(backend_, {.mode = mode, .theme = theme, .clock = [this] { return now_; }}) {
        root_.render(std::move(root));
        root_.pump();
    }

    void keys(std::string_view bytes) {
        root_.feed_input(bytes);
        root_.pump();
    }
    void advance(int ms) {
        now_ += ms;
        root_.pump();
    }
    void render(Element e) {
        root_.render(std::move(e));
        root_.pump();
    }
    void resize(Size s) {
        screen();
        backend_.set_size(s);
        screen_.resize(s.w, s.h);
        root_.pump();
    }

    std::string screen() {
        screen_.feed(std::string_view(backend_.bytes).substr(seen_));
        seen_ = backend_.bytes.size();
        std::string out;
        int last = -1;
        for (int y = 0; y < backend_.size().h; y++) {
            if (!screen_.row(y).empty()) last = y;
        }
        for (int y = 0; y <= last; y++) {
            if (y > 0) out += '\n';
            out += screen_.row(y);
        }
        return out;
    }

    VtScreen& vt() {
        screen();
        return screen_;
    }
    Root& root() { return root_; }
    MemoryBackend& backend() { return backend_; }

private:
    int64_t now_ = 0;
    MemoryBackend backend_;
    VtScreen screen_;
    size_t seen_ = 0;
    Root root_;
};

}  // namespace tui::test
