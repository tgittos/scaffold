#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../style/style.hpp"

namespace tui {

struct Span {
    std::string text;
    Style style;
    bool operator==(const Span&) const = default;
};

/* Turns text that may contain SGR sequences into styled spans. Every other
 * escape sequence and control character is dropped, except '\n' (kept) and
 * '\t' (expanded to the next multiple of 8 cells), so untrusted text cannot
 * move the cursor. `state` is the style in effect, carried across calls. */
std::vector<Span> ingest_ansi(std::string_view s, Style& state);

}  // namespace tui
