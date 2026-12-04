#include "width.hpp"

#include <algorithm>
#include <iterator>

namespace tui {

namespace {

struct WidthRange {
    char32_t first, last;
    unsigned char width;
};

struct CodepointRange {
    char32_t first, last;
};

#include "width_table.inc"

template <class R, size_t N>
const R* find_range(const R (&table)[N], char32_t cp) {
    const R* it = std::upper_bound(std::begin(table), std::end(table), cp,
                                   [](char32_t c, const R& r) { return c < r.first; });
    if (it == std::begin(table)) return nullptr;
    --it;
    return cp <= it->last ? it : nullptr;
}

}  // namespace

int codepoint_width(char32_t cp) noexcept {
    const WidthRange* r = find_range(kWidthRanges, cp);
    return r ? r->width : 1;
}

bool is_extended_pictographic(char32_t cp) noexcept {
    return find_range(kPictographicRanges, cp) != nullptr;
}

}  // namespace tui
