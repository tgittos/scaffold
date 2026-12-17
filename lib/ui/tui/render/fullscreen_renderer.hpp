#pragma once

#include <optional>

#include "../term/backend.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* What leave() writes, for signal handlers that cannot run it. */
inline constexpr char kFullscreenOff[] = "\x1b[?1002;1006l\x1b[?1049l\x1b[?25h";

/* Draws on the alternate screen with absolute addressing and SGR mouse
 * reporting (button presses, and motion while a button is held) on; leave() turns reporting off and restores the main screen and
 * its scrollback. */
class FullscreenRenderer {
public:
    explicit FullscreenRenderer(Backend& b) : backend_(b) {}

    void enter();
    void frame(const CellBuffer& screen, std::optional<Point> cursor);
    void leave();

private:
    Backend& backend_;
    CellBuffer prev_;
};

}  // namespace tui
