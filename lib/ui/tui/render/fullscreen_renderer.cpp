#include "fullscreen_renderer.hpp"

#include "differ.hpp"
#include "writer.hpp"

namespace tui {

void FullscreenRenderer::enter() {
    Writer w(backend_.caps());
    w.text("\x1b[?1049h");
    /* A fresh alt screen starts with no orphan images: the overlay deletes
     * what the previous one held and a frame host schedules its replay. */
    if (overlay_) overlay_->reenter(w);
    w.text("\x1b[?1002;1006h\x1b[>1u");
    backend_.write(w.out());
    backend_.write(kInputModesOn);
    clear_screen();
}

void FullscreenRenderer::clear() {
    Writer w(backend_.caps());
    if (overlay_) overlay_->delete_all(w);
    w.to(0, 0);
    w.clear_eos();
    backend_.write(w.out());
    prev_ = CellBuffer();
}

void FullscreenRenderer::clear_screen() {
    Writer w(backend_.caps());
    w.to(0, 0);
    w.clear_eos();
    backend_.write(w.out());
    prev_ = CellBuffer();
}

std::vector<Rect> FullscreenRenderer::frame(const CellBuffer& screen, std::optional<Point> cursor) {
    return frame(screen, cursor, overlay_);
}

std::vector<Rect> FullscreenRenderer::frame(const CellBuffer& screen, std::optional<Point> cursor,
                                            FrameOverlay* overlay) {
    Writer w(backend_.caps());
    w.sync(true);
    w.cursor(false);
    std::vector<Rect> touched;
    for (const RowPatch& p : diff_rows(prev_, screen)) {
        const Rect written{p.first, p.row, p.last - p.first + 1, 1};
        if (overlay) {
            for (const Rect& view : overlay->view_rects()) {
                const Rect hit = written.intersect(view);
                if (hit.w > 0 && hit.h > 0) {
                    touched.push_back(written);
                    break;
                }
            }
        }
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
    if (overlay) {
        if (!touched.empty()) overlay->cells_written(touched);
        overlay->emit(w);
    }
    if (cursor) {
        w.to(cursor->y, cursor->x);
        w.cursor(true);
    }
    w.sync(false);
    backend_.write(w.out());
    prev_ = screen;
    return touched;
}

void FullscreenRenderer::leave() {
    Writer w(backend_.caps());
    if (overlay_) overlay_->delete_all(w);
    w.reset();
    w.text(kFullscreenOff);
    w.text(kInputModesOff);
    backend_.write(w.out());
    prev_ = CellBuffer();
}

}  // namespace tui
