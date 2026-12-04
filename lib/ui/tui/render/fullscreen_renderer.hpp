#pragma once

#include <optional>

#include "../term/backend.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* Draws on the alternate screen with absolute addressing; the main screen
 * and its scrollback are restored by leave(). */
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
