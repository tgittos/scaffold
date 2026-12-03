#pragma once

#include <string>
#include <string_view>

#include "../core/element.hpp"
#include "highlight.hpp"

namespace tui {

struct CodeBlockProps {
    std::string code;
    std::string language;
    bool line_numbers = false;
    bool operator==(const CodeBlockProps&) const = default;
};

/* A rounded box headed by the language name; lines hard-wrap. */
Element CodeBlock(CodeBlockProps p, Key key = {});

/* One highlighted, hard-wrapping line; `st` carries state to the next line. */
Element CodeLine(std::string_view line, std::string_view language, HighlightState& st);

}  // namespace tui
