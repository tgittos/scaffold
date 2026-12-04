#pragma once

#include <optional>

#include "../term/backend.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* Draws a live region below everything already in the terminal's
 * scrollback. Committed rows are written once above the live region and
 * scroll away with the terminal; the live region is diffed and redrawn. */
class InlineRenderer {
public:
    explicit InlineRenderer(Backend& b) : backend_(b) {}

    /* One frame, one write. `cursor` is in live-region coordinates; without
     * it the cursor stays hidden. */
    void frame(const CellBuffer* commit, const CellBuffer& live, std::optional<Point> cursor);
    void on_resize(Size s);  // the next frame repaints the whole live region
    void teardown();         // cursor below the live region, style reset, cursor shown

private:
    Backend& backend_;
    CellBuffer prev_;
    int live_rows_ = 0;     // rows the live region occupies on screen
    int cursor_row_ = 0;    // cursor row within the live region
    int cursor_col_ = 0;    // cursor column on that row
    int reflow_up_ = -1;    // rows to move up after a resize; -1 = no resize pending
};

}  // namespace tui
