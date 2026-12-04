#pragma once

#include "../core/hooks.hpp"
#include "../style/theme.hpp"
#include "cell_buffer.hpp"

namespace tui {

/* Paints laid-out host instances under `inst` into `out`. Static items are
 * not painted here; Root commits them separately. */
void paint(Instance& inst, const Theme& theme, CellBuffer& out);

/* Static instances under `inst`, in tree order. */
void collect_statics(Instance& inst, std::vector<Instance*>& out);

/* The last cursor request in tree order, in buffer coordinates. */
std::optional<Point> find_cursor(Instance& inst);

}  // namespace tui
