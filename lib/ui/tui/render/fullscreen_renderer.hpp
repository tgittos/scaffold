#pragma once

#include <optional>

#include "../term/backend.hpp"
#include "../term/raw_mode.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* What leave() writes, for signal handlers that cannot run it (they write
 * kInputModesOff after it too). Restores the main screen. */
inline constexpr char kFullscreenOff[] = "\x1b[<u\x1b[?1002;1006l\x1b[?1049l\x1b[?25h";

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
    explicit FullscreenRenderer(Backend& b) : backend_(b) {}

    void enter();
    /* Clears and forgets the last frame without re-entering, for a resize. */
    void clear();
    void frame(const CellBuffer& screen, std::optional<Point> cursor);
    void leave();

private:
    Backend& backend_;
    CellBuffer prev_;
};

}  // namespace tui
