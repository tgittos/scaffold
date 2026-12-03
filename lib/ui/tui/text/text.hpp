#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace tui {

/* Terminal cells occupied by s; escape sequences and controls count 0. */
int cell_width(std::string_view s) noexcept;

enum class Truncate { End, Middle, Start };

/* Fits s into max_cells by dropping whole clusters and inserting ellipsis at
 * the cut. For End, any escape sequence in the dropped part becomes one
 * trailing reset so colour cannot bleed past the ellipsis; for Middle the
 * dropped escapes follow the ellipsis, and for Start they precede it. */
std::string truncate(std::string_view s, int max_cells, Truncate where = Truncate::End,
                     std::string_view ellipsis = "…");

enum class Wrap { Word, Hard };

/* Splits s into lines of at most width cells (width < 1 is treated as 1).
 * Each '\n' ends a line. A cluster wider than width occupies a row alone. */
std::vector<std::string> wrap(std::string_view s, int width, Wrap mode = Wrap::Word);

/* Each tab becomes spaces to the next multiple of `stop` cells, counted from
 * the start of s or its last newline. */
std::string expand_tabs(std::string_view s, int stop = 8);

}  // namespace tui
