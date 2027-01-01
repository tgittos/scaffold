#pragma once

#include "../core/hooks.hpp"
#include "../style/theme.hpp"
#include "cell_buffer.hpp"

namespace tui {

struct MediaGeometrySet;

/* Paints laid-out host instances under `inst` into `out`. Static items are
 * not painted here; Root commits them separately. When `media` is given, a
 * Box carrying `media_tag` appends {tag, absolute rect, active clip} to it
 * (the same rects used to paint this frame). */
void paint(Instance& inst, const Theme& theme, CellBuffer& out, MediaGeometrySet* media = nullptr);

}  // namespace tui
