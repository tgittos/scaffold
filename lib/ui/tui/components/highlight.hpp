#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tui {

/* Bytes [begin, end) of a line painted with a theme token. */
struct HlSpan {
    size_t begin, end;
    std::string token;
    bool operator==(const HlSpan&) const = default;
};

/* Carried from one line to the next. */
struct HighlightState {
    int block_comment_depth = 0;
    char open_quote = 0;
};

using Highlighter = std::function<std::vector<HlSpan>(std::string_view line, HighlightState& st)>;

void register_highlighter(std::string language, Highlighter fn);
const Highlighter& highlighter_for(std::string_view language);  // generic_highlighter when unregistered

/* Quoted strings with backslash escapes, numbers outside identifiers, and
 * `//` or `#` comments to the end of the line. */
std::vector<HlSpan> generic_highlighter(std::string_view line, HighlightState& st);

}  // namespace tui
