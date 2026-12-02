#include "differ.hpp"

namespace tui {

std::vector<RowPatch> diff_rows(const CellBuffer& prev, const CellBuffer& next) {
    std::vector<RowPatch> patches;
    const int w = next.width();
    const bool full = prev.width() != w;
    for (int y = 0; y < next.height(); y++) {
        if (full || y >= prev.height()) {
            patches.push_back({y, 0, w - 1, true});
            continue;
        }
        int first = -1, last = -1;
        for (int x = 0; x < w; x++) {
            if (!(prev.at(x, y) == next.at(x, y))) {
                if (first < 0) first = x;
                last = x;
            }
        }
        if (first < 0) continue;
        if (next.at(first, y).wide_cont && first > 0) first--;
        if (last + 1 < w && next.at(last + 1, y).wide_cont) last++;
        patches.push_back({y, first, last, next.used_width(y) < prev.used_width(y)});
    }
    return patches;
}

}  // namespace tui
