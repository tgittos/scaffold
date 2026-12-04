#include "painter.hpp"

#include <algorithm>

#include "../text/ansi.hpp"
#include "../text/text.hpp"

namespace tui {

namespace {

struct Glyphs {
    const char *tl, *tr, *bl, *br, *h, *v;
};

Glyphs glyphs_for(BorderStyle b) {
    switch (b) {
        case BorderStyle::Single: return {"┌", "┐", "└", "┘", "─", "│"};
        case BorderStyle::Double: return {"╔", "╗", "╚", "╝", "═", "║"};
        case BorderStyle::Round: return {"╭", "╮", "╰", "╯", "─", "│"};
        case BorderStyle::Bold: return {"┏", "┓", "┗", "┛", "━", "┃"};
        case BorderStyle::Ascii: return {"+", "+", "+", "+", "-", "|"};
        case BorderStyle::None: break;
    }
    return {" ", " ", " ", " ", " ", " "};
}

Style token_style(const Theme& theme, const std::string& token) { return apply(Style{}, theme.token(token)); }

Style text_style(const Style& base, const Theme& theme, const TextProps& p) {
    Style s = apply(base, theme.token(p.color));
    return apply(s, StylePatch{.bold = p.bold, .dim = p.dim, .italic = p.italic, .underline = p.underline,
                               .inverse = p.inverse, .strikethrough = p.strikethrough});
}

/* Text with its spans' styles encoded as SGR, so wrapping and truncation
 * (which keep escapes zero-width) carry style through every line. */
void encode_spans(const Node& n, const Style& base, const Theme& theme, Style& cur, std::string& out) {
    const Style s = text_style(base, theme, std::get<TextProps>(n.props));
    constexpr TermStyleCaps lossless{ColorDepth::TrueColor, true};
    if (!n.text.empty()) {
        append_sgr(out, cur, s, lossless);
        cur = s;
        out += n.text;
    }
    for (const Element& c : n.children) {
        if (c && c->kind == NodeKind::Text) encode_spans(*c, s, theme, cur, out);
    }
}

std::vector<std::string> text_lines(const std::string& encoded, TextWrap mode, int width) {
    if (mode == TextWrap::Wrap) return wrap(encoded, width, Wrap::Word);
    if (mode == TextWrap::Hard) return wrap(encoded, width, Wrap::Hard);
    const Truncate where = mode == TextWrap::TruncateStart  ? Truncate::Start
                           : mode == TextWrap::TruncateMiddle ? Truncate::Middle
                                                               : Truncate::End;
    std::vector<std::string> lines;
    size_t start = 0;
    while (true) {
        const size_t nl = encoded.find('\n', start);
        const std::string line = encoded.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        lines.push_back(truncate(line, width, where));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return lines;
}

void paint_text(const Instance& inst, const Theme& theme, CellBuffer& out, Rect clip, int dy, const Style& base) {
    const Rect r = inst.layout.rect;
    std::string encoded;
    Style cur = base;
    encode_spans(*inst.element, base, theme, cur, encoded);
    const TextWrap mode = std::get<TextProps>(inst.element->props).wrap;
    const std::vector<std::string> lines = text_lines(encoded, mode, std::max(1, r.w));
    /* Lines past the rect overflow like CSS text; an ancestor with
     * Overflow::Hidden clips them. */
    Style state = base;
    for (int i = 0; i < static_cast<int>(lines.size()); i++) {
        int x = r.x;
        for (const Span& span : ingest_ansi(lines[static_cast<size_t>(i)], state)) {
            x += out.put_text(x, r.y + i - dy, span.text, span.style, clip);
        }
    }
}

void paint_border(const Instance& inst, const BoxProps& p, const Theme& theme, CellBuffer& out, Rect clip, int dy) {
    const Rect r{inst.layout.rect.x, inst.layout.rect.y - dy, inst.layout.rect.w, inst.layout.rect.h};
    if (r.w <= 0 || r.h <= 0) return;
    const Glyphs g = glyphs_for(p.border);
    const Style s = token_style(theme, p.border_token);
    const int x0 = r.x, x1 = r.x + r.w - 1, y0 = r.y, y1 = r.y + r.h - 1;
    auto put = [&](int x, int y, const char* glyph) { out.put_text(x, y, glyph, s, clip); };
    if (p.border_top) {
        for (int x = x0; x <= x1; x++) put(x, y0, g.h);
        if (p.border_left) put(x0, y0, g.tl);
        if (p.border_right) put(x1, y0, g.tr);
    }
    if (p.border_bottom && (y1 != y0 || !p.border_top)) {
        for (int x = x0; x <= x1; x++) put(x, y1, g.h);
        if (p.border_left) put(x0, y1, g.bl);
        if (p.border_right) put(x1, y1, g.br);
    }
    const int vy0 = y0 + (p.border_top ? 1 : 0), vy1 = y1 - (p.border_bottom ? 1 : 0);
    for (int y = vy0; y <= vy1; y++) {
        if (p.border_left) put(x0, y, g.v);
        if (p.border_right && (x1 != x0 || !p.border_left)) put(x1, y, g.v);
    }
}

void paint_instance(Instance& inst, const Theme& theme, CellBuffer& out, Rect clip, int dy, const Style& base) {
    switch (inst.kind) {
        case NodeKind::Text:
            paint_text(inst, theme, out, clip, dy, base);
            return;
        case NodeKind::Box: {
            if (inst.layout.style.display_none) return;
            const auto& p = std::get<BoxProps>(inst.element->props);
            const Rect r{inst.layout.rect.x, inst.layout.rect.y - dy, inst.layout.rect.w, inst.layout.rect.h};
            /* Children paint over the box background, so they inherit it. */
            const Style inner = p.background.empty() ? base : token_style(theme, p.background);
            if (!p.background.empty()) out.fill(r.intersect(clip), inner);
            if (p.border != BorderStyle::None) paint_border(inst, p, theme, out, clip, dy);
            Rect child_clip = clip;
            if (p.overflow == Overflow::Hidden) {
                const Edges& b = inst.layout.style.border;
                child_clip = clip.intersect({r.x + b.left, r.y + b.top, r.w - b.left - b.right, r.h - b.top - b.bottom});
            }
            /* A scroll offset never runs past the laid-out content. */
            const Edges& bd = inst.layout.style.border;
            const int view_h = inst.layout.rect.h - bd.top - bd.bottom;
            const int scroll = p.overflow == Overflow::Hidden
                                   ? std::clamp(p.scroll_y, 0, std::max(0, content_height(inst.layout) - view_h))
                                   : p.scroll_y;
            for (auto& c : inst.children) paint_instance(*c, theme, out, child_clip, dy + scroll, inner);
            return;
        }
        case NodeKind::Static:
            return;
        case NodeKind::Fragment:
        case NodeKind::Component:
            for (auto& c : inst.children) paint_instance(*c, theme, out, clip, dy, base);
            return;
    }
}

Instance* first_host(Instance& inst) {
    if (inst.kind == NodeKind::Box || inst.kind == NodeKind::Text) return &inst;
    for (auto& c : inst.children) {
        if (Instance* h = first_host(*c)) return h;
    }
    return nullptr;
}

void find_cursor_in(Instance& inst, std::optional<Point>& found) {
    if (inst.cursor) {
        if (Instance* h = first_host(inst)) {
            const LayoutStyle& s = h->layout.style;
            found = Point{h->layout.rect.x + s.border.left + s.padding.left + inst.cursor->x,
                          h->layout.rect.y + s.border.top + s.padding.top + inst.cursor->y};
        }
    }
    for (auto& c : inst.children) find_cursor_in(*c, found);
}

}  // namespace

void paint(Instance& inst, const Theme& theme, CellBuffer& out) {
    paint_instance(inst, theme, out, {0, 0, out.width(), out.height()}, 0, Style{});
}

void collect_statics(Instance& inst, std::vector<Instance*>& out) {
    if (inst.kind == NodeKind::Static) out.push_back(&inst);
    for (auto& c : inst.children) collect_statics(*c, out);
}

std::optional<Point> find_cursor(Instance& inst) {
    std::optional<Point> found;
    find_cursor_in(inst, found);
    return found;
}

}  // namespace tui
