#include "code_block.hpp"

#include <vector>

#include "../core/hooks.hpp"
#include "../text/text.hpp"

namespace tui {

namespace {

Element code_render(const CodeBlockProps& p, Hooks&) {
    std::vector<std::string_view> lines;
    std::string_view rest = p.code;
    for (size_t nl; (nl = rest.find('\n')) != std::string_view::npos; rest.remove_prefix(nl + 1)) {
        lines.push_back(rest.substr(0, nl));
    }
    if (!rest.empty() || lines.empty()) lines.push_back(rest);

    std::vector<Element> rows;
    if (!p.language.empty()) rows.push_back(Text({.dim = true}, p.language));
    const std::string last = std::to_string(lines.size());
    HighlightState st;
    for (size_t i = 0; i < lines.size(); i++) {
        Element code = CodeLine(lines[i], p.language, st);
        if (!p.line_numbers) {
            rows.push_back(std::move(code));
            continue;
        }
        std::string num = std::to_string(i + 1);
        num.insert(0, last.size() - num.size(), ' ');
        rows.push_back(Box({}, {Box({.shrink = 0, .padding_right = 1}, {Text({.dim = true}, num)}), Box({.grow = 1}, {std::move(code)})}));
    }
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100), .padding_x = 1, .border = BorderStyle::Round,
                .border_token = "code.border"},
               std::move(rows));
}

}  // namespace

Element CodeLine(std::string_view raw, std::string_view language, HighlightState& st) {
    const std::string expanded = expand_tabs(raw);
    const std::string_view line = expanded;
    std::vector<Element> spans;
    size_t at = 0;
    for (const HlSpan& s : highlighter_for(language)(line, st)) {
        if (s.begin > at) spans.push_back(Text({.color = "code.text"}, std::string(line.substr(at, s.begin - at))));
        spans.push_back(Text({.color = s.token}, std::string(line.substr(s.begin, s.end - s.begin))));
        at = s.end;
    }
    if (at < line.size() || spans.empty()) spans.push_back(Text({.color = "code.text"}, std::string(line.substr(at))));
    return Text({.wrap = TextWrap::Hard}, std::move(spans));
}

Element CodeBlock(CodeBlockProps p, Key key) { return create(code_render, std::move(p), std::move(key)); }

}  // namespace tui
