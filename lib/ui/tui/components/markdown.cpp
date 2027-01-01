#include "markdown.hpp"

#include <map>

#include "../core/hooks.hpp"
#include "code_block.hpp"
#include "table.hpp"

namespace tui {

namespace {

std::string plain(const std::vector<Inline>& inlines) {
    std::string out;
    for (const Inline& i : inlines) out += i.kind == Inline::Text || i.kind == Inline::Code ? i.text : plain(i.children);
    return out;
}

/* Flattens nested inlines into styled spans; each level adds to `base`. */
void spans(std::vector<Element>& out, const std::vector<Inline>& inlines, TextProps base) {
    for (const Inline& i : inlines) {
        TextProps p = base;
        switch (i.kind) {
            case Inline::Text: out.push_back(Text(p, i.text)); break;
            case Inline::Code:
                p.color = "code.text";
                out.push_back(Text(p, i.text));
                break;
            case Inline::Bold: p.bold = true; spans(out, i.children, p); break;
            case Inline::Italic: p.italic = true; spans(out, i.children, p); break;
            case Inline::Strike: p.strikethrough = true; spans(out, i.children, p); break;
            case Inline::Link: {
                p.color = "link";
                p.underline = true;
                spans(out, i.children, p);
                if (plain(i.children) != i.url) out.push_back(Text({.dim = true}, " (" + i.url + ")"));
                break;
            }
        }
    }
}

/* Table cells are strings, so their inlines become SGR-styled text; code
 * spans lose only their backticks. */
std::string inline_ansi(const std::vector<Inline>& inlines) {
    std::string out;
    auto styled = [&](const char* on, const char* off, const std::vector<Inline>& children) {
        out += on;
        out += inline_ansi(children);
        out += off;
    };
    for (const Inline& i : inlines) {
        switch (i.kind) {
            case Inline::Text:
            case Inline::Code: out += i.text; break;
            case Inline::Bold: styled("\x1b[1m", "\x1b[22m", i.children); break;
            case Inline::Italic: styled("\x1b[3m", "\x1b[23m", i.children); break;
            case Inline::Strike: styled("\x1b[9m", "\x1b[29m", i.children); break;
            case Inline::Link:
                styled("\x1b[4m", "\x1b[24m", i.children);
                if (plain(i.children) != i.url) out += " (" + i.url + ")";
                break;
        }
    }
    return out;
}

Element inline_text(const std::vector<Inline>& inlines, TextProps base = {}) {
    std::vector<Element> out;
    spans(out, inlines, base);
    return Text({}, std::move(out));
}

Element gutter(const char* glyph) {
    return Box({.shrink = 0, .padding_right = 1}, {Text({.color = "code.border"}, glyph)});
}

struct BlockElement {
    Element operator()(const MdParagraph& b) const { return inline_text(b.inlines, {.color = token}); }
    Element operator()(const MdHeading& b) const {
        TextProps p{.color = "heading"};
        if (b.level == 1) p.underline = true;
        return inline_text(b.inlines, p);
    }
    Element operator()(const MdListItem& b) const {
        const std::string marker = b.ordered ? std::to_string(b.number) + "." : "•";
        return Box({.padding_left = 2 * b.depth},
                   {Box({.shrink = 0, .padding_right = 1}, {Text({.color = token}, marker)}),
                    Box({.grow = 1}, {inline_text(b.inlines, {.color = token})})});
    }
    Element operator()(const MdCodeLine& b) const {
        switch (b.pos) {
            case MdCodeLine::Open:
                return Text({.color = "code.border"}, b.language.empty() ? "╭─" : "╭─ " + b.language);
            case MdCodeLine::Close: return Text({.color = "code.border"}, "╰─");
            case MdCodeLine::Body: break;
        }
        HighlightState fresh;
        return Box({}, {gutter("│"), Box({.grow = 1}, {CodeLine(b.text, b.language, st ? *st : fresh)})});
    }
    Element operator()(const MdTable& b) const {
        auto cell = [](const std::string& s) { return inline_ansi(parse_inlines(s, false)); };
        TableProps t;
        for (size_t i = 0; i < b.header.size(); i++) {
            t.columns.push_back({.header = cell(b.header[i]), .align = i < b.align.size() ? b.align[i] : ColAlign::Left});
        }
        for (const auto& row : b.rows) {
            std::vector<std::string> cells;
            for (const std::string& c : row) cells.push_back(cell(c));
            t.rows.push_back(std::move(cells));
        }
        return Table(std::move(t));
    }
    Element operator()(const MdQuote& b) const {
        std::vector<Element> out = {Text({.dim = true}, "▎ ")};
        spans(out, b.inlines, {.dim = true, .italic = true});
        return Text({}, std::move(out));
    }
    Element operator()(const MdRule&) const {
        /* Clipped to one row, a hard-wrapped run of rules fills any width. */
        std::string line;
        for (int i = 0; i < 512; i++) line += "─";
        return Box({.width = Dim::pct(100), .height = Dim::cells(1), .overflow = Overflow::Hidden},
                   {Text({.dim = true, .wrap = TextWrap::Hard}, line)});
    }
    /* A media block is drawn by the app from the frame host (view.cpp); this
     * is the text a sink without one prints in its place. */
    Element operator()(const MdMedia& b) const {
        const std::string title = b.title.empty() ? b.view : b.title;
        return Box({.direction = FlexDirection::Column},
                   {Text({}, "[media: " + title + "]"), Text({}, "graphics not supported in this terminal")});
    }
    HighlightState* st;
    std::string token;
};

Element markdown_render(const MarkdownProps& p, Hooks&) {
    MarkdownStream m;
    m.append(p.source);
    m.finish();
    const std::vector<MdBlock> blocks = m.take_stable();
    std::map<int, HighlightState> fences;
    int fence = -1;
    std::vector<Element> rows;
    for (size_t i = 0; i < blocks.size(); i++) {
        const auto* code = std::get_if<MdCodeLine>(&blocks[i]);
        if (code && code->pos == MdCodeLine::Open) fence++;
        Element e = render_block(blocks[i], code ? &fences[fence] : nullptr);
        if (i > 0 && markdown_gap(blocks[i - 1], blocks[i]) > 0) {
            e = Box({.direction = FlexDirection::Column, .margin_top = markdown_gap(blocks[i - 1], blocks[i])}, {e});
        }
        rows.push_back(std::move(e));
    }
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100)}, std::move(rows));
}

}  // namespace

Element render_block(const MdBlock& b, HighlightState* st, const std::string& token) {
    return std::visit(BlockElement{st, token}, b);
}

Element Markdown(MarkdownProps p, Key key) { return create(markdown_render, std::move(p), std::move(key)); }

}  // namespace tui
