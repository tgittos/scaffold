#pragma once

#include <vector>

#include "cell_buffer.hpp"

namespace tui {

/* Cells [first, last] of `row` must be rewritten; clear_tail means the row's
 * used width shrank, so the rest of the row is erased after the run. */
struct RowPatch {
    int row;
    int first;
    int last;
    bool clear_tail;
};

/* Rows of next that differ from prev. A width change, or a row prev does not
 * have, is a full-row patch. Runs never start or end inside a wide cell. */
std::vector<RowPatch> diff_rows(const CellBuffer& prev, const CellBuffer& next);

}  // namespace tui
