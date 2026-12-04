#pragma once

#include <string>

#include "../core/element.hpp"
#include "highlight.hpp"
#include "markdown_parse.hpp"

namespace tui {

/* One parsed block as elements. A code body line highlights with `st`, the
 * state of its fence; without one it starts fresh. */
/* `token` styles paragraph and list text. */
Element render_block(const MdBlock& b, HighlightState* st = nullptr, const std::string& token = "text");

struct MarkdownProps {
    std::string source;
    bool operator==(const MarkdownProps&) const = default;
};

/* A whole document, its blocks separated by markdown_gap() blank rows. */
Element Markdown(MarkdownProps p, Key key = {});

}  // namespace tui
