#pragma once

#include <string>

#include "core/element.hpp"
#include "render/cell_buffer.hpp"
#include "style/theme.hpp"

namespace tui {

/* Renders an element headlessly: no terminal, no threads, clock at 0.
 * Static items come first, then the live tree. rows == 0 means content
 * height. */
CellBuffer render_to_cells(Element e, int cols, int rows = 0, const Theme& theme = theme_default());

/* render_to_cells as text: rows joined by '\n', trailing spaces trimmed. */
std::string render_to_string(Element e, int cols, int rows = 0, const Theme& theme = theme_default());

}  // namespace tui
