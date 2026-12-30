#include "fullscreen_renderer.hpp"

#include "differ.hpp"
#include "writer.hpp"

namespace tui {

void FullscreenRenderer::enter() {
    backend_.write("\x1b[?1049h\x1b[?1002;1006h\x1b[>1u");
    backend_.write(kInputModesOn);
    clear();
}

void FullscreenRenderer::clear() {
    Writer w(backend_.caps());
    w.to(0, 0);
    w.clear_eos();
    backend_.write(w.out());
    prev_ = CellBuffer();
}

void FullscreenRenderer::frame(const CellBuffer& screen, std::optional<Point> cursor) {
    Writer w(backend_.caps());
    w.sync(true);
    w.cursor(false);
    for (const RowPatch& p : diff_rows(prev_, screen)) {
        w.to(p.row, p.first);
        for (int x = p.first; x <= p.last; x++) {
            const Cell& c = screen.at(x, p.row);
            if (c.wide_cont) continue;
            w.style(c.style);
            w.text(c.cluster);
        }
        w.reset();
        /* After the last column the terminal is in pending wrap, where CSI K
         * would erase that column. */
        if (p.clear_tail && p.last < screen.width() - 1) w.clear_eol();
    }
    if (cursor) {
        w.to(cursor->y, cursor->x);
        w.cursor(true);
    }
    w.sync(false);
    backend_.write(w.out());
    prev_ = screen;
}

void FullscreenRenderer::leave() {
    Writer w(backend_.caps());
    w.reset();
    w.text(kFullscreenOff);
    w.text(kInputModesOff);
    backend_.write(w.out());
    prev_ = CellBuffer();
}

}  // namespace tui
