#pragma once

#include <cstddef>
#include <string_view>

namespace tui {

/* One unit that never splits on screen: a grapheme cluster (the subset of
 * UAX #29 that changes cell width), a single control character, or a whole
 * escape sequence. Escape sequences and controls have width 0. */
struct Cluster {
    size_t offset;
    size_t len;
    int width;
};

/* Cluster starting at s[pos] (pos < s.size()); len is always at least 1. */
Cluster next_cluster(std::string_view s, size_t pos) noexcept;

}  // namespace tui
