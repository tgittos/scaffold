#pragma once

#include <cstdio>
#include <map>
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
    /* Per transcript item, by seq: the blocks, or the text bytes plus one, that
     * have been written. An item can be removed after it was written (a closed
     * media view), leaving an earlier item to grow again, so progress belongs
     * to the item and not to the call. */
    std::map<uint64_t, size_t> written_;
    bool wrote_out_ = false, wrote_err_ = false;  // a stream needs a separator before its next item
    std::optional<MdBlock> last_block_;
    HighlightState fence_;
};

/* The one-line summary printed to stderr after a non-interactive turn. */
std::string footer_text(const Status& st);

}  // namespace tui::app
