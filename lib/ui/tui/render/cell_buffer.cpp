#include "cell_buffer.hpp"

#include <algorithm>

#include "../text/cluster.hpp"

namespace tui {

CellBuffer::CellBuffer(int w, int h) : w_(std::max(0, w)), h_(std::max(0, h)),
                                       cells_(static_cast<size_t>(w_ * h_)) {}

void CellBuffer::resize(int w, int h) {
    w_ = std::max(0, w);
    h_ = std::max(0, h);
    cells_.assign(static_cast<size_t>(w_ * h_), Cell{});
}

void CellBuffer::clear() { std::fill(cells_.begin(), cells_.end(), Cell{}); }

/* Writes c at (x, y), blanking the other half of any wide cell it splits. */
void CellBuffer::put_cell(int x, int y, Cell c) {
    if (at(x, y).wide_cont && x > 0) at(x - 1, y) = Cell{" ", at(x - 1, y).style, false};
    if (!at(x, y).wide_cont && x + 1 < w_ && at(x + 1, y).wide_cont) {
        at(x + 1, y) = Cell{" ", at(x + 1, y).style, false};
    }
    at(x, y) = std::move(c);
}

int CellBuffer::put_text(int x, int y, std::string_view text, const Style& s, Rect clip) {
    clip = clip.intersect({0, 0, w_, h_});
    if (y < clip.y || y >= clip.y + clip.h) return 0;
    const int right = clip.x + clip.w;
    int cx = x;
    for (size_t pos = 0; pos < text.size();) {
        const Cluster c = next_cluster(text, pos);
        const std::string_view piece = text.substr(pos, c.len);
        pos += c.len;
        if (c.width == 0) continue;
        if (cx >= right) break;
        if (cx < clip.x) {
            if (cx + c.width > clip.x && clip.x < right) put_cell(clip.x, y, Cell{" ", s, false});
            cx += c.width;
            continue;
        }
        if (c.width == 2 && cx + 1 >= right) {
            put_cell(cx, y, Cell{" ", s, false});
            cx += 1;
            break;
        }
        put_cell(cx, y, Cell{std::string(piece), s, false});
        if (c.width == 2) {
            if (cx + 2 < w_ && at(cx + 2, y).wide_cont) at(cx + 2, y) = Cell{" ", at(cx + 2, y).style, false};
            at(cx + 1, y) = Cell{"", s, true};
        }
        cx += c.width;
    }
    return cx - x;
}

void CellBuffer::fill(Rect r, const Style& s) {
    r = r.intersect({0, 0, w_, h_});
    for (int y = r.y; y < r.y + r.h; y++) {
        for (int x = r.x; x < r.x + r.w; x++) put_cell(x, y, Cell{" ", s, false});
    }
}

int CellBuffer::used_width(int y) const {
    for (int x = w_; x > 0; x--) {
        if (!(at(x - 1, y) == Cell{})) return x;
    }
    return 0;
}

std::string CellBuffer::row_text(int y) const {
    std::string out;
    for (int x = 0; x < w_; x++) {
        if (!at(x, y).wide_cont) out += at(x, y).cluster;
    }
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

}  // namespace tui
