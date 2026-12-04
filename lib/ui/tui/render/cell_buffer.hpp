#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../geometry.hpp"
#include "../style/style.hpp"

namespace tui {

/* One terminal cell. A wide cluster occupies its cell plus a following
 * wide_cont cell with an empty cluster. */
struct Cell {
    std::string cluster = " ";
    Style style;
    bool wide_cont = false;
    bool operator==(const Cell&) const = default;
};

class CellBuffer {
public:
    explicit CellBuffer(int w = 0, int h = 0);

    int width() const { return w_; }
    int height() const { return h_; }
    const Cell& at(int x, int y) const { return cells_[static_cast<size_t>(y * w_ + x)]; }
    Cell& at(int x, int y) { return cells_[static_cast<size_t>(y * w_ + x)]; }

    void resize(int w, int h);  // contents cleared
    void clear();

    /* Writes text from (x, y) within clip, cluster by cluster; escape
     * sequences and controls are skipped. A wide cluster that would cross the
     * clip's right edge is written as a space. Returns cells advanced. */
    int put_text(int x, int y, std::string_view text, const Style& s, Rect clip);
    void fill(Rect r, const Style& s);

    int used_width(int y) const;      // last non-default cell + 1
    std::string row_text(int y) const;  // clusters, trailing spaces trimmed

private:
    void put_cell(int x, int y, Cell c);
    int w_, h_;
    std::vector<Cell> cells_;
};

}  // namespace tui
