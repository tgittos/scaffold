#include "layout.hpp"

#include <algorithm>
#include <climits>

namespace tui {

namespace {

using Avail = std::optional<int>;  // nullopt = unbounded or indefinite
constexpr int kHuge = INT_MAX / 4;

Avail resolve(Dim d, Avail parent) {
    switch (d.kind) {
        case Dim::Cells: return d.value;
        case Dim::Percent:
            if (parent) return *parent * d.value / 100;
            return std::nullopt;
        case Dim::Auto: return std::nullopt;
    }
    return std::nullopt;
}

/* min wins over max, as in CSS. */
int bound(int v, int lo, int hi) { return std::max(lo, std::min(v, hi)); }
int min_of(Dim d, Avail parent) { return std::max(0, resolve(d, parent).value_or(0)); }
int max_of(Dim d, Avail parent) { return resolve(d, parent).value_or(INT_MAX); }
Avail shrink_by(Avail a, int n) { return a ? Avail(std::max(0, *a - n)) : std::nullopt; }

bool is_row(FlexDirection d) { return d == FlexDirection::Row || d == FlexDirection::RowReverse; }
bool is_reverse(FlexDirection d) { return d == FlexDirection::RowReverse || d == FlexDirection::ColumnReverse; }
int edges_x(const LayoutStyle& s) { return s.padding.left + s.padding.right + s.border.left + s.border.right; }
int edges_y(const LayoutStyle& s) { return s.padding.top + s.padding.bottom + s.border.top + s.border.bottom; }
bool in_flow(const LayoutNode& n) { return !n.style.display_none && n.style.position == Position::Relative; }

thread_local bool g_caching = false;
int key_of(Avail a) { return a ? *a : -1; }

Size natural_size(LayoutNode& n, Avail avail_w, Avail pw, Avail ph, Avail forced_w = std::nullopt);

struct Item {
    LayoutNode* node;
    int base = 0, size = 0, cross = 0;
    int min_main = 0, max_main = INT_MAX;
    int margin_main = 0, margin_cross = 0;
    int pos_main = 0, pos_cross = 0;
    bool frozen = false;
    bool nat_valid = false;  // natural size computed in the base pass
    Size nat;
};

struct FlexPlan {
    std::vector<Item> items;
    std::vector<std::vector<Item*>> lines;
    std::vector<int> line_cross;
    int main_used = 0;
    int cross_used = 0;
};

/* Distributes `amount` cells by integer weights; leftovers go one each to
 * items in order, so the parts always sum to `amount`. */
std::vector<int> distribute(int amount, const std::vector<long>& weights) {
    std::vector<int> out(weights.size(), 0);
    long total = 0;
    for (long w : weights) total += w;
    if (total <= 0 || amount <= 0) return out;
    int given = 0;
    for (size_t i = 0; i < weights.size(); i++) {
        out[i] = static_cast<int>(static_cast<long>(amount) * weights[i] / total);
        given += out[i];
    }
    for (size_t i = 0; given < amount && i < weights.size(); i++) {
        if (weights[i] > 0) {
            out[i]++;
            given++;
        }
    }
    return out;
}

int gaps(size_t n, int gap) { return n > 1 ? gap * static_cast<int>(n - 1) : 0; }

/* CSS Flexbox §9.7: resolve flexible lengths with the freeze loop. Each
 * pass with a nonzero violation freezes at least one item. */
void resolve_flexible(std::vector<Item*>& line, int main, int gap) {
    int hyp = gaps(line.size(), gap);
    for (Item* it : line) hyp += bound(it->base, it->min_main, it->max_main) + it->margin_main;
    const bool growing = hyp < main;
    for (Item* it : line) {
        const LayoutStyle& s = it->node->style;
        it->size = bound(it->base, it->min_main, it->max_main);
        it->frozen = hyp == main || (growing ? s.grow == 0 : s.shrink == 0);
    }
    while (true) {
        std::vector<Item*> open;
        int used = gaps(line.size(), gap);
        for (Item* it : line) {
            used += it->margin_main + (it->frozen ? it->size : it->base);
            if (!it->frozen) open.push_back(it);
        }
        if (open.empty()) return;
        const int free = main - used;
        std::vector<long> weights;
        for (Item* it : open) {
            const LayoutStyle& s = it->node->style;
            weights.push_back(free >= 0 ? s.grow : static_cast<long>(s.shrink) * std::max(1, it->base));
        }
        const std::vector<int> shares = distribute(std::abs(free), weights);
        int violation = 0;
        std::vector<int> targets;
        for (size_t i = 0; i < open.size(); i++) {
            const int target = open[i]->base + (free >= 0 ? shares[i] : -shares[i]);
            targets.push_back(target);
            open[i]->size = bound(std::max(0, target), open[i]->min_main, open[i]->max_main);
            violation += open[i]->size - target;
        }
        if (violation == 0) return;
        for (size_t i = 0; i < open.size(); i++) {
            if ((violation > 0 && open[i]->size > targets[i]) || (violation < 0 && open[i]->size < targets[i])) {
                open[i]->frozen = true;
            }
        }
    }
}

/* The flex algorithm for n's in-flow children inside an inner box. Sizing
 * (for_layout = false) uses it to find content size; layout uses it to place
 * children, so both always agree. pct_h is the height percentages resolve
 * against: the inner height only when n's height is definite. */
FlexPlan plan_flex(const LayoutNode& n, Avail inner_w, Avail inner_h, Avail pct_h, bool for_layout) {
    const LayoutStyle& s = n.style;
    const bool row = is_row(s.direction);
    const Avail main_avail = row ? inner_w : inner_h;
    const Avail cross_avail = row ? inner_h : inner_w;
    const Avail pct_main = row ? inner_w : pct_h;
    const Avail pct_cross = row ? pct_h : inner_w;
    const int main_gap = row ? s.column_gap : s.row_gap;
    const int cross_gap = row ? s.row_gap : s.column_gap;

    FlexPlan plan;
    for (LayoutNode* c : n.children) {
        if (!in_flow(*c)) continue;
        const LayoutStyle& cs = c->style;
        Item it{c};
        it.margin_main = row ? cs.margin.left + cs.margin.right : cs.margin.top + cs.margin.bottom;
        it.margin_cross = row ? cs.margin.top + cs.margin.bottom : cs.margin.left + cs.margin.right;
        Avail base = resolve(cs.basis, pct_main);
        if (!base) base = resolve(row ? cs.width : cs.height, pct_main);
        if (!base) {
            if (row) {
                base = natural_size(*c, shrink_by(main_avail, it.margin_main), inner_w, pct_h).w;
            } else {
                it.nat = natural_size(*c, shrink_by(cross_avail, it.margin_cross), inner_w, pct_h);
                it.nat_valid = true;
                base = it.nat.h;
            }
        }
        it.base = std::max(0, *base);
        it.min_main = min_of(row ? cs.min_width : cs.min_height, pct_main);
        it.max_main = max_of(row ? cs.max_width : cs.max_height, pct_main);
        plan.items.push_back(it);
    }

    int content_main = gaps(plan.items.size(), main_gap);
    for (const Item& it : plan.items) content_main += bound(it.base, it.min_main, it.max_main) + it.margin_main;
    const int main = main_avail.value_or(content_main);

    plan.lines.emplace_back();
    int line_used = 0;
    for (Item& it : plan.items) {
        const int outer = bound(it.base, it.min_main, it.max_main) + it.margin_main;
        if (s.wrap != FlexWrap::NoWrap && main_avail && !plan.lines.back().empty() &&
            line_used + main_gap + outer > main) {
            plan.lines.emplace_back();
            line_used = 0;
        }
        line_used += (plan.lines.back().empty() ? 0 : main_gap) + outer;
        plan.lines.back().push_back(&it);
    }

    for (auto& line : plan.lines) {
        resolve_flexible(line, main, main_gap);
        int cross_max = 0, main_line = gaps(line.size(), main_gap);
        for (Item* it : line) {
            const LayoutStyle& cs = it->node->style;
            Avail set = resolve(row ? cs.height : cs.width, pct_cross);
            if (set) {
                it->cross = *set;
            } else if (row) {
                it->cross = natural_size(*it->node, std::nullopt, inner_w, pct_h, it->size).h;
            } else if (it->nat_valid) {
                it->cross = it->nat.w;
            } else {
                it->cross = natural_size(*it->node, shrink_by(cross_avail, it->margin_cross), inner_w, pct_h).w;
            }
            it->cross = bound(it->cross, min_of(row ? cs.min_height : cs.min_width, pct_cross),
                              max_of(row ? cs.max_height : cs.max_width, pct_cross));
            cross_max = std::max(cross_max, it->cross + it->margin_cross);
            main_line += it->size + it->margin_main;
        }
        plan.line_cross.push_back(cross_max);
        plan.main_used = std::max(plan.main_used, main_line);
    }
    if (for_layout && plan.lines.size() == 1 && cross_avail) plan.line_cross[0] = *cross_avail;
    plan.cross_used = gaps(plan.line_cross.size(), cross_gap);
    for (int c : plan.line_cross) plan.cross_used += c;
    return plan;
}

/* Border-box size n takes before its parent flexes it: at most avail_w wide
 * (fit-content), or exactly forced_w. pw/ph are what percentages resolve
 * against (nullopt when indefinite). */
Size natural_size(LayoutNode& n, Avail avail_w, Avail pw, Avail ph, Avail forced_w) {
    const LayoutStyle& s = n.style;
    if (s.display_none) return {};
    const bool cacheable = g_caching && n.gen != 0;
    const int aw = key_of(avail_w), pwk = key_of(pw), phk = key_of(ph), fwk = key_of(forced_w);
    if (cacheable) {
        for (const LayoutNode::SizeMemo& m : n.memo) {
            if (m.gen == n.gen && m.aw == aw && m.pw == pwk && m.ph == phk && m.fw == fwk) return m.size;
        }
    }

    const int ex = edges_x(s), ey = edges_y(s);
    Avail w = forced_w ? forced_w : resolve(s.width, pw);
    Avail h = resolve(s.height, ph);
    const Avail inner_w = w ? Avail(std::max(0, *w - ex)) : shrink_by(avail_w, ex);
    const Avail inner_h = h ? Avail(std::max(0, *h - ey)) : std::nullopt;

    Size content;
    if (n.measure && n.children.empty()) {
        content = n.measure(inner_w.value_or(kHuge));
    } else {
        const FlexPlan plan = plan_flex(n, inner_w, inner_h, inner_h, false);
        content = is_row(s.direction) ? Size{plan.main_used, plan.cross_used} : Size{plan.cross_used, plan.main_used};
    }
    int width = w ? *w : content.w + ex;
    if (!w && avail_w) width = std::min(width, std::max(*avail_w, ex));
    int height = h ? *h : content.h + ey;
    if (!forced_w) width = bound(width, min_of(s.min_width, pw), max_of(s.max_width, pw));
    height = bound(height, min_of(s.min_height, ph), max_of(s.max_height, ph));
    const Size out{std::max(0, width), std::max(0, height)};
    if (cacheable) {
        n.memo[n.memo_next] = {n.gen, aw, pwk, phk, fwk, out};
        n.memo_next = (n.memo_next + 1) % 2;
    }
    return out;
}

void place_main(std::vector<Item*>& line, int main, int gap, Justify justify) {
    int used = gaps(line.size(), gap);
    for (Item* it : line) used += it->size + it->margin_main;
    const int leftover = std::max(0, main - used);
    const int n = static_cast<int>(line.size());
    int start = 0;
    std::vector<int> spacing(static_cast<size_t>(std::max(0, n - 1)), 0);
    switch (justify) {
        case Justify::Start: break;
        case Justify::Center: start = leftover / 2; break;
        case Justify::End: start = leftover; break;
        case Justify::SpaceBetween:
            if (n > 1) spacing = distribute(leftover, std::vector<long>(static_cast<size_t>(n - 1), 1));
            break;
        case Justify::SpaceAround:
        case Justify::SpaceEvenly: {
            const bool evenly = justify == Justify::SpaceEvenly;
            const int unit = n > 0 ? leftover / (evenly ? n + 1 : 2 * n) : 0;
            start = unit;
            for (int& sp : spacing) sp = evenly ? unit : 2 * unit;
            break;
        }
    }
    int pos = start;
    for (int i = 0; i < n; i++) {
        Item* it = line[static_cast<size_t>(i)];
        it->pos_main = pos;
        pos += it->size + it->margin_main + gap;
        if (i < n - 1) pos += spacing[static_cast<size_t>(i)];
    }
}

void zero_subtree(LayoutNode& n) {
    n.rect = {};
    n.dirty = false;
    for (LayoutNode* c : n.children) zero_subtree(*c);
}

bool layout(LayoutNode& n, Rect box, bool height_definite);

void layout_children(LayoutNode& n, Rect content, Rect padding_box, bool height_definite) {
    const LayoutStyle& s = n.style;
    const bool row = is_row(s.direction);
    const int main = row ? content.w : content.h;
    const int cross = row ? content.h : content.w;
    const int main_gap = row ? s.column_gap : s.row_gap;
    const int cross_gap = row ? s.row_gap : s.column_gap;
    const Avail pct_h = height_definite ? Avail(content.h) : std::nullopt;
    const Avail pct_cross = row ? pct_h : Avail(content.w);

    for (LayoutNode* c : n.children) {
        if (c->style.display_none) zero_subtree(*c);
    }

    FlexPlan plan = plan_flex(n, content.w, content.h, pct_h, true);

    int cross_used = gaps(plan.line_cross.size(), cross_gap);
    for (int c : plan.line_cross) cross_used += c;
    const int cross_free = std::max(0, cross - cross_used);
    int cross_pos = 0;
    if (plan.lines.size() > 1 && s.align_content == Align::Center) cross_pos = cross_free / 2;
    if (plan.lines.size() > 1 && s.align_content == Align::End) cross_pos = cross_free;

    for (size_t l = 0; l < plan.lines.size(); l++) {
        place_main(plan.lines[l], main, main_gap, s.justify);
        for (Item* it : plan.lines[l]) {
            const LayoutStyle& cs = it->node->style;
            const Align a = cs.align_self == Align::Auto ? s.align_items : cs.align_self;
            const bool auto_cross = !resolve(row ? cs.height : cs.width, pct_cross).has_value();
            const int room = plan.line_cross[l] - it->margin_cross;
            if (a == Align::Stretch && auto_cross) {
                it->cross = bound(std::max(0, room), min_of(row ? cs.min_height : cs.min_width, pct_cross),
                                  max_of(row ? cs.max_height : cs.max_width, pct_cross));
            }
            int offset = 0;
            if (a == Align::Center) offset = (room - it->cross) / 2;
            if (a == Align::End) offset = room - it->cross;
            it->pos_cross = cross_pos + std::max(0, offset);
        }
        cross_pos += plan.line_cross[l] + cross_gap;
    }

    bool relaid = false;
    for (Item& it : plan.items) {
        const LayoutStyle& cs = it.node->style;
        const int main_off = is_reverse(s.direction) ? main - it.pos_main - it.size - it.margin_main : it.pos_main;
        const int cross_off = s.wrap == FlexWrap::WrapReverse ? cross - it.pos_cross - it.cross - it.margin_cross
                                                              : it.pos_cross;
        const Rect r = row ? Rect{content.x + main_off + cs.margin.left, content.y + cross_off + cs.margin.top,
                                  it.size, it.cross}
                           : Rect{content.x + cross_off + cs.margin.left, content.y + main_off + cs.margin.top,
                                  it.cross, it.size};
        const Align a = cs.align_self == Align::Auto ? s.align_items : cs.align_self;
        const bool own_height = resolve(cs.height, pct_h).has_value();
        const bool child_definite = own_height || (height_definite && (row ? a == Align::Stretch : true));
        relaid |= layout(*it.node, r, child_definite);
    }

    for (LayoutNode* c : n.children) {
        if (c->style.display_none || c->style.position != Position::Absolute) continue;
        const LayoutStyle& cs = c->style;
        const Avail pb_h = height_definite ? Avail(padding_box.h) : std::nullopt;
        int w = resolve(cs.width, padding_box.w).value_or(-1);
        if (w < 0) {
            w = (cs.left && cs.right) ? std::max(0, padding_box.w - *cs.left - *cs.right)
                                      : natural_size(*c, padding_box.w, padding_box.w, pb_h).w;
        }
        Avail h = resolve(cs.height, pb_h);
        if (!h && cs.top && cs.bottom) h = std::max(0, padding_box.h - *cs.top - *cs.bottom);
        if (!h) h = natural_size(*c, std::nullopt, padding_box.w, pb_h, w).h;
        int x = padding_box.x, y = padding_box.y;
        if (cs.left) x += *cs.left;
        else if (cs.right) x = padding_box.x + padding_box.w - *cs.right - w;
        if (cs.top) y += *cs.top;
        else if (cs.bottom) y = padding_box.y + padding_box.h - *cs.bottom - *h;
        relaid |= layout(*c, {x, y, w, *h}, resolve(cs.height, pb_h).has_value() || (cs.top && cs.bottom));
    }
    /* A child laid out anew may paint differently, and the bounds of this box
     * are relative to its children's rects. */
    if (relaid) n.paint_gen = 0;
}

bool layout(LayoutNode& n, Rect box, bool height_definite) {
    box.w = std::max(0, box.w);
    box.h = std::max(0, box.h);
    /* An unchanged subtree laid out into the same box lands in the same
     * place, so its children's rects from the last pass are still right. */
    if (n.gen != 0 && n.laid_gen == n.gen && n.laid_definite == height_definite && n.rect == box) return false;
    n.rect = box;
    n.laid_gen = n.gen;
    n.laid_definite = height_definite;
    n.paint_gen = 0;
    n.dirty = false;
    const LayoutStyle& s = n.style;
    const Rect padding_box{box.x + s.border.left, box.y + s.border.top,
                           std::max(0, box.w - s.border.left - s.border.right),
                           std::max(0, box.h - s.border.top - s.border.bottom)};
    const Rect content{padding_box.x + s.padding.left, padding_box.y + s.padding.top,
                       std::max(0, padding_box.w - s.padding.left - s.padding.right),
                       std::max(0, padding_box.h - s.padding.top - s.padding.bottom)};
    layout_children(n, content, padding_box, height_definite);
    return true;
}

}  // namespace

void compute_layout(LayoutNode& root, int available_width, std::optional<int> available_height) {
    g_caching = true;
    const LayoutStyle& s = root.style;
    int w = resolve(s.width, available_width).value_or(available_width);
    w = std::max(0, bound(w, min_of(s.min_width, available_width), max_of(s.max_width, available_width)));
    Avail h = resolve(s.height, available_height);
    const bool definite = h.has_value() || available_height.has_value();
    if (!h) h = available_height ? available_height : Avail(natural_size(root, w, available_width, std::nullopt, w).h);
    const int height = bound(*h, min_of(s.min_height, available_height), max_of(s.max_height, available_height));
    layout(root, {0, 0, w, height}, definite);
    g_caching = false;
}

uint64_t next_layout_gen() {
    static uint64_t counter = 1;
    return ++counter;
}

void layout_paint_bounds(LayoutNode& n) {
    if (n.gen != 0 && n.paint_gen == n.gen) return;
    int left = 0, top = 0, right = n.rect.w, bottom = n.rect.h;
    if (n.measure) {
        /* Text overflows a squeezed rect downward. */
        /* Painted at least one cell wide, like paint_text(). */
        const Size s = n.measure(std::max(1, n.rect.w));
        right = std::max(right, s.w);
        bottom = std::max(bottom, s.h);
    }
    bool escapes = false;
    for (LayoutNode* c : n.children) {
        if (c->style.display_none) continue;
        if (c->style.position == Position::Absolute) {
            escapes = true;
            continue;
        }
        layout_paint_bounds(*c);
        escapes = escapes || c->escapes;
        const int dx = c->rect.x - n.rect.x + c->paint_dx;
        const int dy = c->rect.y - n.rect.y + c->paint_dy;
        left = std::min(left, dx);
        top = std::min(top, dy);
        right = std::max(right, dx + c->paint_w);
        bottom = std::max(bottom, dy + c->paint_h);
    }
    n.paint_dx = left;
    n.paint_dy = top;
    n.paint_w = std::max(0, right - left);
    n.paint_h = std::max(0, bottom - top);
    n.escapes = escapes;
    n.paint_gen = n.gen;
}

void mark_dirty(LayoutNode& n) { n.dirty = true; }

}  // namespace tui

namespace tui {

int content_height(const LayoutNode& n) {
    const int top = n.rect.y + n.style.border.top;
    int bottom = top + n.style.padding.top;
    for (const LayoutNode* c : n.children) {
        if (c->style.display_none) continue;
        /* Text overflows a squeezed rect, so a leaf counts its measured height. */
        const int h = c->measure ? std::max(c->rect.h, c->measure(c->rect.w).h) : c->rect.h;
        bottom = std::max(bottom, c->rect.y + h + c->style.margin.bottom);
    }
    return bottom + n.style.padding.bottom - top;
}

}  // namespace tui
