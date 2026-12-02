#include "element.hpp"

namespace tui {

namespace {

int pick(std::optional<int> side, std::optional<int> axis, std::optional<int> all) {
    return side.value_or(axis.value_or(all.value_or(0)));
}

std::shared_ptr<Node> make(NodeKind kind, Key key) {
    auto n = std::make_shared<Node>();
    n->kind = kind;
    n->key = std::move(key);
    return n;
}

}  // namespace

LayoutStyle to_layout(const BoxProps& p) {
    LayoutStyle s;
    s.direction = p.direction;
    s.wrap = p.wrap;
    s.justify = p.justify;
    s.align_items = p.align_items;
    s.align_self = p.align_self;
    s.grow = p.grow;
    s.shrink = p.shrink;
    s.basis = p.basis;
    s.width = p.width;
    s.height = p.height;
    s.min_width = p.min_width;
    s.min_height = p.min_height;
    s.max_width = p.max_width;
    s.max_height = p.max_height;
    s.padding = {pick(p.padding_top, p.padding_y, p.padding), pick(p.padding_right, p.padding_x, p.padding),
                 pick(p.padding_bottom, p.padding_y, p.padding), pick(p.padding_left, p.padding_x, p.padding)};
    s.margin = {pick(p.margin_top, p.margin_y, p.margin), pick(p.margin_right, p.margin_x, p.margin),
                pick(p.margin_bottom, p.margin_y, p.margin), pick(p.margin_left, p.margin_x, p.margin)};
    if (p.border != BorderStyle::None) {
        s.border = {p.border_top ? 1 : 0, p.border_right ? 1 : 0, p.border_bottom ? 1 : 0, p.border_left ? 1 : 0};
    }
    s.row_gap = p.row_gap.value_or(p.gap);
    s.column_gap = p.column_gap.value_or(p.gap);
    s.position = p.position;
    s.top = p.top;
    s.right = p.right;
    s.bottom = p.bottom;
    s.left = p.left;
    s.overflow = p.overflow;
    s.display_none = p.display_none;
    return s;
}

Element Box(BoxProps p, std::vector<Element> children, Key key) {
    auto n = make(NodeKind::Box, std::move(key));
    n->props = std::move(p);
    n->children = std::move(children);
    return n;
}

Element Text(TextProps p, std::string content, Key key) {
    auto n = make(NodeKind::Text, std::move(key));
    n->props = std::move(p);
    n->text = std::move(content);
    return n;
}

Element Text(TextProps p, std::vector<Element> spans, Key key) {
    auto n = make(NodeKind::Text, std::move(key));
    n->props = std::move(p);
    n->children = std::move(spans);
    return n;
}

Element Fragment(std::vector<Element> children, Key key) {
    auto n = make(NodeKind::Fragment, std::move(key));
    n->children = std::move(children);
    return n;
}

Element Static(size_t count, std::function<Element(size_t)> render_item, Key key) {
    auto n = make(NodeKind::Static, std::move(key));
    n->props = StaticDesc{count, std::move(render_item)};
    return n;
}

}  // namespace tui
