#pragma once

#include "../core/hooks.hpp"
#include "../style/theme.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* Paints laid-out host instances under `inst` into `out`. Static items are
 * not painted here; Root commits them separately. */
void paint(Instance& inst, const Theme& theme, CellBuffer& out);

}  // namespace tui
