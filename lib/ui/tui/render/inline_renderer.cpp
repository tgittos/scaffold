#include "inline_renderer.hpp"

#include <algorithm>

#include "differ.hpp"
#include "writer.hpp"

namespace tui {

namespace {

void emit_cells(Writer& w, const CellBuffer& b, int y, int first, int last) {
    for (int x = first; x <= last; x++) {
        const Cell& c = b.at(x, y);
        if (c.wide_cont) continue;
        w.style(c.style);
        w.text(c.cluster);
    }
    w.reset();
}

/* The bottom max_rows rows of live; `offset` is the first row kept. */
CellBuffer bottom_rows(const CellBuffer& live, int max_rows, int& offset) {
    offset = std::max(0, live.height() - max_rows);
    CellBuffer view(live.width(), live.height() - offset);
    for (int y = 0; y < view.height(); y++) {
        for (int x = 0; x < view.width(); x++) view.at(x, y) = live.at(x, y + offset);
    }
    return view;
}

}  // namespace

void InlineRenderer::frame(const CellBuffer* commit, const CellBuffer& live, std::optional<Point> cursor) {
    /* One row stays free so the live region never scrolls its own top off. */
    const int max_rows = std::max(1, backend_.size().h - 1);
    int offset = 0;
    const CellBuffer view = bottom_rows(live, max_rows, offset);
    if (cursor) {
        if (cursor->y >= offset) cursor->y -= offset;
        else cursor.reset();
    }

    Writer w(backend_.caps());
    w.sync(true);
    w.cursor(false);
    int cur = cursor_row_;
    int col = cursor_col_;

    const bool committing = commit != nullptr && commit->height() > 0;
    if (committing || reflow_up_ >= 0 || prev_.width() != view.width()) {
        w.up(reflow_up_ >= 0 ? reflow_up_ : cursor_row_);
        w.cr();
        w.clear_eos();
        if (committing) {
            for (int y = 0; y < commit->height(); y++) {
                emit_cells(w, *commit, y, 0, commit->used_width(y) - 1);
                w.text("\r\n");
            }
        }
        for (int y = 0; y < view.height(); y++) {
            if (y > 0) w.text("\r\n");
            emit_cells(w, view, y, 0, view.used_width(y) - 1);
        }
        cur = std::max(0, view.height() - 1);
        col = view.height() > 0 ? view.used_width(cur) : 0;
    } else {
        int on_screen = std::max(1, live_rows_);
        auto move_to = [&](int row) {
            if (row < cur) {
                w.up(cur - row);
                cur = row;
                return;
            }
            const int within = std::min(row, on_screen - 1);
            if (within > cur) w.down(within - cur);
            cur = std::max(cur, within);
            while (cur < row) {
                w.text("\r\n");
                cur++;
                col = 0;
            }
            on_screen = std::max(on_screen, cur + 1);
        };
        for (const RowPatch& p : diff_rows(prev_, view)) {
            move_to(p.row);
            w.col(p.first);
            emit_cells(w, view, p.row, p.first, p.last);
            col = p.last + 1;
            /* After the last column the terminal is in pending wrap, where
             * CSI K would erase that column. */
            if (p.clear_tail && p.last < view.width() - 1) w.clear_eol();
        }
        if (view.height() < live_rows_) {
            move_to(view.height());
            w.cr();
            w.clear_eos();
            col = 0;
            if (view.height() > 0) move_to(view.height() - 1);
        }
    }

    if (cursor) {
        if (cursor->y < cur) w.up(cur - cursor->y);
        if (cursor->y > cur) w.down(cursor->y - cur);
        cur = cursor->y;
        w.col(cursor->x);
        col = cursor->x;
        w.cursor(true);
    }
    w.sync(false);
    backend_.write(w.out());

    prev_ = view;
    live_rows_ = view.height();
    cursor_row_ = cur;
    cursor_col_ = col;
    reflow_up_ = -1;
}

void InlineRenderer::on_resize(Size s) {
    /* The terminal may have rewrapped rows above the cursor at the new width;
     * count where the top of the live region now is. */
    const int w = std::max(1, s.w);
    int up = 0;
    for (int y = 0; y < cursor_row_ && y < prev_.height(); y++) {
        up += std::max(1, (prev_.used_width(y) + w - 1) / w);
    }
    up += cursor_col_ / w;
    reflow_up_ = up;
}

void InlineRenderer::teardown() {
    Writer w(backend_.caps());
    if (live_rows_ - 1 > cursor_row_) w.down(live_rows_ - 1 - cursor_row_);
    w.text("\r\n");
    w.reset();
    w.cursor(true);
    backend_.write(w.out());
    live_rows_ = 0;
    cursor_row_ = 0;
    cursor_col_ = 0;
    prev_ = CellBuffer();
}

}  // namespace tui
