#pragma once

#include <cstdio>
#include <optional>
#include <string>

#include "../components/highlight.hpp"
#include "state.hpp"

namespace tui::app {

/* Writes transcript items as they commit, as text with no escapes: blocks
 * render through the same components as the terminal view, at `width`. */
class PlainSink {
public:
    PlainSink(FILE* out, FILE* err, int width) : out_(out), err_(err), width_(width) {}
    void write(const AppState& s);
    void retarget(FILE* out, FILE* err) {
        out_ = out;
        err_ = err;
    }

private:
    void separate(FILE* f, int rows);
    void block(const MdBlock& b);

    FILE* out_;
    FILE* err_;
    int width_;
    size_t item_ = 0;     // transcript item being written
    size_t written_ = 0;  // blocks, or text bytes, of that item already written
    bool wrote_out_ = false, wrote_err_ = false;  // a stream needs a separator before its next item
    std::optional<MdBlock> last_block_;
    HighlightState fence_;
};

/* The one-line summary printed to stderr after a non-interactive turn. */
std::string footer_text(const Status& st);

}  // namespace tui::app
