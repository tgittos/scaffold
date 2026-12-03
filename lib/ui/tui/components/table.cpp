#include "table.hpp"

#include <algorithm>

#include "../core/hooks.hpp"
#include "../layout/layout.hpp"
#include "../text/cluster.hpp"
#include "../text/text.hpp"

namespace tui {

namespace {

struct Glyphs {
    const char *h, *v, *tl, *tm, *tr, *ml, *mm, *mr, *bl, *bm, *br;
};

Glyphs glyphs_for(BorderStyle b) {
    switch (b) {
        case BorderStyle::Round: return {"─", "│", "╭", "┬", "╮", "├", "┼", "┤", "╰", "┴", "╯"};
        case BorderStyle::Double: return {"═", "║", "╔", "╦", "╗", "╠", "╬", "╣", "╚", "╩", "╝"};
        case BorderStyle::Bold: return {"━", "┃", "┏", "┳", "┓", "┣", "╋", "┫", "┗", "┻", "┛"};
        case BorderStyle::Ascii: return {"-", "|", "+", "+", "+", "+", "+", "+", "+", "+", "+"};
        default: return {"─", "│", "┌", "┬", "┐", "├", "┼", "┤", "└", "┴", "┘"};
    }
}

std::string repeat(const char* s, int n) {
    std::string out;
    for (int i = 0; i < n; i++) out += s;
    return out;
}

std::vector<std::string> cell_lines(const std::string& s, int w, TextWrap wrap) {
    const std::string text = expand_tabs(s);
    std::vector<std::string> lines;
    switch (wrap) {
        case TextWrap::Wrap: lines = tui::wrap(text, w, Wrap::Word); break;
        case TextWrap::Hard: lines = tui::wrap(text, w, Wrap::Hard); break;
        case TextWrap::TruncateEnd: lines = {truncate(text, w, Truncate::End)}; break;
        case TextWrap::TruncateMiddle: lines = {truncate(text, w, Truncate::Middle)}; break;
        case TextWrap::TruncateStart: lines = {truncate(text, w, Truncate::Start)}; break;
    }
    if (lines.empty()) lines.emplace_back();
    /* Each line paints as its own Text, so it replays the escapes of the
     * lines before it and resets at its end, keeping styles off the border. */
    std::string escapes;
    for (std::string& line : lines) {
        std::string seen;
        for (size_t pos = 0; pos < line.size(); pos += next_cluster(line, pos).len) {
            if (line[pos] == '\x1b') seen.append(line, pos, next_cluster(line, pos).len);
        }
        line.insert(0, escapes);
        escapes += seen;
        if (!escapes.empty()) line += "\x1b[0m";
    }
    return lines;
}

/* Widest unbreakable run of a cell: the narrowest the column can go without
 * splitting a word. */
int min_content(const std::string& s, TextWrap wrap) {
    if (wrap != TextWrap::Wrap) return 1;
    int widest = 1;
    const std::string text = expand_tabs(s);
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find_first_of(" \n", start);
        if (end == std::string::npos) end = text.size();
        widest = std::max(widest, cell_width(std::string_view(text).substr(start, end - start)));
        start = end + 1;
    }
    return widest;
}

std::string align(const std::string& s, int w, ColAlign a) {
    const int pad = std::max(0, w - cell_width(s));
    const int left = a == ColAlign::Right ? pad : a == ColAlign::Center ? pad / 2 : 0;
    return std::string(static_cast<size_t>(left), ' ') + s + std::string(static_cast<size_t>(pad - left), ' ');
}

Element rule(const std::vector<int>& widths, const Glyphs& g, const char* l, const char* m, const char* r, bool bordered) {
    std::string s = bordered ? l : "";
    for (size_t i = 0; i < widths.size(); i++) {
        if (i > 0) s += bordered ? m : "  ";
        s += repeat(g.h, widths[i] + (bordered ? 2 : 0));
    }
    if (bordered) s += r;
    return Text({.color = "table.border", .wrap = TextWrap::TruncateEnd}, s);
}

void add_row(std::vector<Element>& out, const TableProps& p, const std::vector<int>& widths,
             const std::vector<std::string>& cells, bool header, const Glyphs& g) {
    const bool bordered = p.border != BorderStyle::None;
    std::vector<std::vector<std::string>> lines;
    size_t height = 1;
    for (size_t c = 0; c < widths.size(); c++) {
        const std::string text = c < cells.size() ? cells[c] : std::string();
        lines.push_back(cell_lines(text, widths[c], p.columns[c].wrap));
        height = std::max(height, lines.back().size());
    }
    for (size_t y = 0; y < height; y++) {
        std::vector<Element> spans;
        for (size_t c = 0; c < widths.size(); c++) {
            if (bordered) spans.push_back(Text({.color = "table.border"}, g.v));
            else if (c > 0) spans.push_back(Text({}, "  "));
            const std::string& line = y < lines[c].size() ? lines[c][y] : std::string();
            const std::string body = align(line, widths[c], p.columns[c].align);
            TextProps tp;
            if (header) tp.bold = true;
            spans.push_back(Text(tp, bordered ? " " + body + " " : body));
        }
        if (bordered) spans.push_back(Text({.color = "table.border"}, g.v));
        out.push_back(Text({.wrap = TextWrap::TruncateEnd}, std::move(spans)));
    }
}

Element table_render(const TableProps& p, Hooks& h) {
    const Rect rect = h.use_layout_rect();
    const int available = rect.w > 0 ? rect.w : h.use_terminal_size().w;
    const std::vector<int> widths = table_column_widths(p, available);
    const bool bordered = p.border != BorderStyle::None;
    const Glyphs g = glyphs_for(p.border);
    std::vector<Element> out;
    if (bordered) out.push_back(rule(widths, g, g.tl, g.tm, g.tr, true));
    if (p.header) {
        std::vector<std::string> headers;
        for (const Column& c : p.columns) headers.push_back(c.header);
        add_row(out, p, widths, headers, true, g);
        out.push_back(rule(widths, g, g.ml, g.mm, g.mr, bordered));
    }
    for (const auto& row : p.rows) add_row(out, p, widths, row, false, g);
    if (bordered) out.push_back(rule(widths, g, g.bl, g.bm, g.br, true));
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100)}, std::move(out));
}

}  // namespace

std::vector<int> table_column_widths(const TableProps& p, int available) {
    const int n = static_cast<int>(p.columns.size());
    if (n == 0) return {};
    const int chrome = p.border != BorderStyle::None ? 1 + n + 2 * n : 2 * (n - 1);
    std::vector<LayoutNode> cols(static_cast<size_t>(n));
    LayoutNode row;
    row.style.direction = FlexDirection::Row;
    row.style.width = Dim::cells(std::max(n, available - chrome));
    std::vector<int> mins(static_cast<size_t>(n), 1);
    for (int c = 0; c < n; c++) {
        const Column& col = p.columns[static_cast<size_t>(c)];
        LayoutNode& node = cols[static_cast<size_t>(c)];
        auto measure = [&](const std::string& s) {
            mins[static_cast<size_t>(c)] = std::max(mins[static_cast<size_t>(c)], min_content(s, col.wrap));
            int widest = 0;
            const std::string text = expand_tabs(s);
            for (size_t start = 0; start <= text.size();) {
                size_t end = text.find('\n', start);
                if (end == std::string::npos) end = text.size();
                widest = std::max(widest, cell_width(std::string_view(text).substr(start, end - start)));
                start = end + 1;
            }
            return widest;
        };
        int natural = p.header ? measure(col.header) : 0;
        for (const auto& r : p.rows) {
            if (static_cast<size_t>(c) < r.size()) natural = std::max(natural, measure(r[static_cast<size_t>(c)]));
        }
        node.style.basis = col.width.kind == Dim::Auto ? Dim::cells(std::max(1, natural)) : col.width;
        node.style.shrink = 1;
        row.children.push_back(&node);
    }
    /* A column keeps its longest word whole up to an equal share of the
     * space, so short columns never shrink below their words. */
    const int share = std::max(1, (available - chrome) / n);
    for (int c = 0; c < n; c++) {
        cols[static_cast<size_t>(c)].style.min_width = Dim::cells(std::min(mins[static_cast<size_t>(c)], share));
    }
    compute_layout(row, std::max(n, available - chrome), std::nullopt);
    std::vector<int> widths;
    for (const LayoutNode& c : cols) widths.push_back(std::max(1, c.rect.w));
    return widths;
}

Element Table(TableProps p, Key key) { return create(table_render, std::move(p), std::move(key)); }

}  // namespace tui
