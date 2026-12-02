#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tui {

struct Utf8Char {
    char32_t cp;
    uint8_t len;
};

/* Decodes the code point starting at s[pos] (pos < s.size()). Any invalid
 * or truncated sequence yields U+FFFD with len 1, so callers always advance. */
Utf8Char decode_utf8(std::string_view s, size_t pos) noexcept;

}  // namespace tui
