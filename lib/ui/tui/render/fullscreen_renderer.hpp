#pragma once

#include <optional>
#include <vector>

#include "../term/backend.hpp"
#include "../term/raw_mode.hpp"
#include "cell_buffer.hpp"
#include "writer.hpp"

namespace tui {

/* What leave() writes, for signal handlers that cannot run it (they write
 * kInputModesOff after it too). Restores the main screen. */
inline constexpr char kFullscreenOff[] = "\x1b[<u\x1b[?1002;1006l\x1b[?1049l\x1b[?25h";

/* The kitty delete-all a suspend or a terminate writes before kFullscreenOff
 * while the media frame host still had an image on the terminal, so the
 * terminal drops every placement before the shell gets the screen back. A
 * signal handler cannot run FrameHostOverlay, so the bytes sit next to
 * kFullscreenOff. */
inline constexpr char kDeleteAllImages[] = "\x1b_Ga=d,q=2,d=A\x1b\\";

/* Media graphics hooks for the fullscreen renderer. The app's overlay
 * forwards to a FrameHost; tests supply their own. */
class FrameOverlay {
public:
    virtual ~FrameOverlay() = default;
    /* Runs after the row diff and inside the sync block: deletes,
     * transmissions and placements, in that order. */
    virtual void emit(Writer& w) = 0;
    /* Deletes every image and placement; clear() and leave() call it. */
    virtual void delete_all(Writer& w) = 0;
    /* The alternate screen was (re-)entered: enter() calls this instead of
     * delete_all(). The default deletes what delete_all() would; a frame host
     * also has its plugins asked to republish (media/resize + media/refresh,
     * from the next pump() so it carries the frame's geometry) and lets the
     * next plan() retransmit each view from its `placed` buffer. */
    virtual void reenter(Writer& w) { delete_all(w); }
    /* Rects of the media views on screen this frame; a row-diff write that
     * intersects one is reported for re-place trigger (d). */
    virtual const std::vector<Rect>& view_rects() const = 0;
    /* Called before emit() with the row-diff cell rects that hit a view rect,
     * so the overlay can mark those views dirty for this same frame. */
    virtual void cells_written(const std::vector<Rect>& written) { (void)written; }
};

/* Draws on the alternate screen with absolute addressing and SGR mouse
 * reporting (button presses, and motion while a button is held) on; leave() turns reporting off and restores the main screen and
 * its scrollback.
 *
 * Kitty keyboard protocol flag 1 (disambiguate) is pushed after entering the
 * alternate screen and popped before leaving it. Terminals keep a mode stack
 * per screen, so the main screen's stack, and the shell's keys, stay as they
 * were. Modified Enter then arrives as CSI 13;<mods>u and Ctrl+letter as
 * CSI u. Flag 4 is left off: shift-only letters are unambiguous as plain
 * bytes.
 *
 * xterm modifyOtherKeys and bracketed paste are terminal-global rather than
 * per screen, so enter() requests them too (kInputModesOn): kInputModesOff
 * turns them off for a suspend or a fatal signal, and a resume re-enters
 * through enter(). */
class FullscreenRenderer {
public:
    explicit FullscreenRenderer(Backend& b, FrameOverlay* overlay = nullptr) : backend_(b), overlay_(overlay) {}

    /* The overlay enter(), clear(), leave() and frame(screen, cursor) use. */
    void set_overlay(FrameOverlay* overlay) { overlay_ = overlay; }

    void enter();
    /* Clears and forgets the last frame without re-entering, for a resize. */
    void clear();
    /* Writes the row diff, then emits the overlay inside the sync block. Returns
     * the cell rects written that lay inside a view rect (empty without an
     * overlay); the caller hands them to the media host. */
    std::vector<Rect> frame(const CellBuffer& screen, std::optional<Point> cursor);
    std::vector<Rect> frame(const CellBuffer& screen, std::optional<Point> cursor, FrameOverlay* overlay);
    void leave();

private:
    void clear_screen();
    Backend& backend_;
    FrameOverlay* overlay_ = nullptr;
    CellBuffer prev_;
};

}  // namespace tui
