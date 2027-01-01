#include "unity.h"
#include "ui/tui/layout/layout.hpp"

#include <deque>
#include <random>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

/* Owns the nodes of one fixture; children are pointers into it. */
struct Tree {
    std::deque<LayoutNode> nodes;
    LayoutNode& add(LayoutStyle s, LayoutNode* parent = nullptr) {
        nodes.push_back(LayoutNode{});
        LayoutNode& n = nodes.back();
        n.style = s;
        if (parent) parent->children.push_back(&n);
        return n;
    }
};

static void assert_rect(Rect expected, Rect actual) {
    char msg[96];
    snprintf(msg, sizeof(msg), "expected {%d,%d,%d,%d} got {%d,%d,%d,%d}", expected.x, expected.y, expected.w,
             expected.h, actual.x, actual.y, actual.w, actual.h);
    TEST_ASSERT_TRUE_MESSAGE(expected == actual, msg);
}

static LayoutStyle root10(LayoutStyle s = {}) {
    s.width = Dim::cells(10);
    return s;
}

static void test_grow_equal(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.grow = 1, .height = Dim::cells(1)}, &root);
    LayoutNode& b = t.add({.grow = 1, .height = Dim::cells(1)}, &root);
    compute_layout(root, 10, std::nullopt);
    assert_rect({0, 0, 5, 1}, a.rect);
    assert_rect({5, 0, 5, 1}, b.rect);
    assert_rect({0, 0, 10, 1}, root.rect);
}

static void test_grow_ratio_rounds_to_container(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.grow = 1}, &root);
    LayoutNode& b = t.add({.grow = 2}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(4, a.rect.w);
    TEST_ASSERT_EQUAL_INT(6, b.rect.w);
}

static void test_space_between(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.justify = Justify::SpaceBetween}));
    LayoutNode* c[3];
    for (auto& p : c) p = &t.add({.width = Dim::cells(2)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(0, c[0]->rect.x);
    TEST_ASSERT_EQUAL_INT(4, c[1]->rect.x);
    TEST_ASSERT_EQUAL_INT(8, c[2]->rect.x);
}

static void test_padding_and_border(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.direction = FlexDirection::Column, .padding = {1, 1, 1, 1}, .border = {1, 1, 1, 1}}));
    LayoutNode& child = t.add({.height = Dim::cells(1)}, &root);
    compute_layout(root, 10, std::nullopt);
    assert_rect({2, 2, 6, 1}, child.rect);
    TEST_ASSERT_EQUAL_INT(5, root.rect.h);
}

static void test_shrink_by_basis(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.basis = Dim::cells(8)}, &root);
    LayoutNode& b = t.add({.basis = Dim::cells(8)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(5, a.rect.w);
    TEST_ASSERT_EQUAL_INT(5, b.rect.w);
}

static void test_min_width_freezes(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.basis = Dim::cells(8), .min_width = Dim::cells(7)}, &root);
    LayoutNode& b = t.add({.basis = Dim::cells(8)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(7, a.rect.w);
    TEST_ASSERT_EQUAL_INT(3, b.rect.w);
}

static void test_wrap(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.wrap = FlexWrap::Wrap}));
    LayoutNode* c[3];
    for (auto& p : c) p = &t.add({.width = Dim::cells(4), .height = Dim::cells(1)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_TRUE((Point{c[0]->rect.x, c[0]->rect.y} == Point{0, 0}));
    TEST_ASSERT_TRUE((Point{c[1]->rect.x, c[1]->rect.y} == Point{4, 0}));
    TEST_ASSERT_TRUE((Point{c[2]->rect.x, c[2]->rect.y} == Point{0, 1}));
    TEST_ASSERT_EQUAL_INT(2, root.rect.h);
}

static void test_align_center(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.align_items = Align::Center, .height = Dim::cells(3)}));
    LayoutNode& c = t.add({.width = Dim::cells(2), .height = Dim::cells(1)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(1, c.rect.y);
}

static void test_column_gap(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.column_gap = 1}));
    LayoutNode& a = t.add({.width = Dim::cells(2)}, &root);
    LayoutNode& b = t.add({.width = Dim::cells(2)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(0, a.rect.x);
    TEST_ASSERT_EQUAL_INT(3, b.rect.x);
}

static void test_absolute(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& c = t.add({.width = Dim::cells(3), .position = Position::Absolute, .top = 0, .right = 0}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(7, c.rect.x);
    TEST_ASSERT_EQUAL_INT(0, c.rect.y);
    TEST_ASSERT_EQUAL_INT(3, c.rect.w);
}

static void test_text_measure(void) {
    Tree t;
    LayoutNode& root = t.add({.direction = FlexDirection::Column, .width = Dim::cells(6)});
    LayoutNode& text = t.add({}, &root);
    text.measure = [](int w) { return Size{std::min(w, 10), (10 + w - 1) / w}; };
    compute_layout(root, 6, std::nullopt);
    assert_rect({0, 0, 6, 2}, text.rect);
    TEST_ASSERT_EQUAL_INT(2, root.rect.h);
}

static void test_display_none(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.width = Dim::cells(2)}, &root);
    LayoutNode& b = t.add({.width = Dim::cells(2), .display_none = true}, &root);
    LayoutNode& c = t.add({.width = Dim::cells(2)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(0, a.rect.x);
    TEST_ASSERT_TRUE((b.rect == Rect{}));
    TEST_ASSERT_EQUAL_INT(2, c.rect.x);
}

static void test_percent_floors(void) {
    Tree t;
    LayoutNode& root = t.add({.width = Dim::cells(9)});
    LayoutNode& c = t.add({.width = Dim::pct(50)}, &root);
    compute_layout(root, 9, std::nullopt);
    TEST_ASSERT_EQUAL_INT(4, c.rect.w);
}

static void test_tiny_root_never_negative(void) {
    Tree t;
    LayoutNode& root = t.add({.width = Dim::cells(1), .border = {1, 1, 1, 1}});
    LayoutNode& c = t.add({.grow = 1}, &root);
    compute_layout(root, 1, std::nullopt);
    TEST_ASSERT_EQUAL_INT(1, root.rect.w);
    TEST_ASSERT_EQUAL_INT(0, c.rect.w);
    TEST_ASSERT_TRUE(c.rect.h >= 0);
}

static void test_reverse_and_margins(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.direction = FlexDirection::RowReverse}));
    LayoutNode& a = t.add({.width = Dim::cells(2), .margin = {0, 1, 0, 1}}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(7, a.rect.x);
}

static void test_available_height_fixes_root(void) {
    Tree t;
    LayoutNode& root = t.add({.direction = FlexDirection::Column});
    LayoutNode& a = t.add({.grow = 1}, &root);
    compute_layout(root, 10, 4);
    TEST_ASSERT_EQUAL_INT(4, root.rect.h);
    TEST_ASSERT_EQUAL_INT(4, a.rect.h);
}

static MeasureFn text_of(int len) {
    return [len](int w) { return w <= 0 ? Size{0, len} : Size{std::min(w, len), (len + w - 1) / w}; };
}

static void test_row_height_measured_after_shrink(void) {
    Tree t;
    LayoutNode& root = t.add({.direction = FlexDirection::Column, .width = Dim::cells(10)});
    LayoutNode& row = t.add({}, &root);
    LayoutNode& a = t.add({}, &row);
    LayoutNode& b = t.add({}, &row);
    a.measure = text_of(10);
    b.measure = text_of(10);
    compute_layout(root, 10, std::nullopt);
    assert_rect({0, 0, 10, 2}, row.rect);
    assert_rect({0, 0, 5, 2}, a.rect);
    assert_rect({5, 0, 5, 2}, b.rect);
}

static void test_cross_measured_at_flexed_width(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& a = t.add({.width = Dim::cells(20)}, &root);
    a.measure = text_of(20);
    compute_layout(root, 10, std::nullopt);
    assert_rect({0, 0, 10, 2}, a.rect);
}

static void test_auto_width_container_capped_to_available(void) {
    Tree t;
    LayoutNode& root = t.add({.direction = FlexDirection::Column, .align_items = Align::Start, .width = Dim::cells(10)});
    LayoutNode& row = t.add({}, &root);
    LayoutNode& a = t.add({}, &row);
    LayoutNode& b = t.add({}, &row);
    a.measure = text_of(8);
    b.measure = text_of(8);
    compute_layout(root, 10, std::nullopt);
    assert_rect({0, 0, 10, 2}, row.rect);
}

static void test_one_column_bordered_box_consistent(void) {
    for (int w : {0, 1, 2}) {
        Tree t;
        LayoutNode& root = t.add({.direction = FlexDirection::Column, .width = Dim::cells(w), .border = {1, 1, 1, 1}});
        LayoutNode& text = t.add({}, &root);
        text.measure = text_of(5);
        compute_layout(root, w, std::nullopt);
        TEST_ASSERT_EQUAL_INT(7, root.rect.h);
    }
}

static void test_absolute_left_right_height_at_resolved_width(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.height = Dim::cells(4)}));
    LayoutNode& a = t.add({.position = Position::Absolute, .right = 2, .left = 1}, &root);
    a.measure = text_of(20);
    compute_layout(root, 10, std::nullopt);
    assert_rect({1, 0, 7, 3}, a.rect);
}

static void test_percent_height_of_auto_parent_is_auto(void) {
    Tree t;
    LayoutNode& root = t.add({.direction = FlexDirection::Column, .width = Dim::cells(10)});
    LayoutNode& a = t.add({.height = Dim::pct(50)}, &root);
    LayoutNode& b = t.add({.height = Dim::cells(4)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(0, a.rect.h);
    assert_rect({0, 0, 10, 4}, b.rect);
}

static void test_basis_used_for_content_size(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.wrap = FlexWrap::Wrap}));
    for (int i = 0; i < 3; i++) t.add({.basis = Dim::cells(4), .height = Dim::cells(1)}, &root);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(2, root.rect.h);
}

static void test_min_beats_max(void) {
    Tree t;
    LayoutNode& root = t.add({.width = Dim::cells(1)});
    LayoutNode& a = t.add({.min_width = Dim::cells(1), .max_width = Dim::pct(50)}, &root);
    compute_layout(root, 1, std::nullopt);
    TEST_ASSERT_EQUAL_INT(1, a.rect.w);
}

static void test_display_none_zeroes_whole_subtree(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& hidden = t.add({.display_none = true}, &root);
    LayoutNode& child = t.add({}, &hidden);
    LayoutNode& grandchild = t.add({.width = Dim::cells(1)}, &child);
    grandchild.rect = {3, 0, 1, 1};
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_TRUE((grandchild.rect == Rect{}));
}

/* Builds a random tree of depth <= 4 and up to 5 children per node. */
static LayoutNode& random_tree(Tree& t, std::mt19937& rng, int depth, LayoutNode* parent) {
    auto pick = [&](int n) { return (int)(rng() % (unsigned)n); };
    LayoutStyle s;
    s.direction = (FlexDirection)pick(4);
    s.wrap = pick(4) == 0 ? FlexWrap::Wrap : FlexWrap::NoWrap;
    s.justify = (Justify)pick(6);
    s.align_items = (Align)(1 + pick(4));
    s.grow = pick(3);
    s.shrink = pick(2);
    if (pick(2)) s.width = Dim::cells(pick(12));
    if (pick(3) == 0) s.height = Dim::cells(pick(6));
    if (pick(4) == 0) s.basis = Dim::pct(pick(100));
    if (pick(4) == 0) s.padding = {pick(2), pick(2), pick(2), pick(2)};
    if (pick(4) == 0) s.margin = {pick(2), pick(2), pick(2), pick(2)};
    s.column_gap = pick(2);
    s.row_gap = pick(2);
    LayoutNode& n = t.add(s, parent);
    if (depth < 4) {
        const int kids = pick(6);
        for (int i = 0; i < kids; i++) random_tree(t, rng, depth + 1, &n);
    }
    if (n.children.empty() && pick(2)) {
        const int len = pick(20);
        n.measure = [len](int w) { return w <= 0 ? Size{0, len} : Size{std::min(w, len), (len + w - 1) / w}; };
    }
    return n;
}

static void check_invariants(const LayoutNode& n) {
    TEST_ASSERT_TRUE(n.rect.w >= 0 && n.rect.h >= 0);
    const bool row = n.style.direction == FlexDirection::Row || n.style.direction == FlexDirection::RowReverse;
    if (n.style.wrap == FlexWrap::NoWrap) {
        std::vector<const LayoutNode*> flow;
        for (const LayoutNode* c : n.children) {
            if (!c->style.display_none && c->style.position == Position::Relative) flow.push_back(c);
        }
        for (size_t i = 0; i < flow.size(); i++) {
            for (size_t j = i + 1; j < flow.size(); j++) {
                const Rect a = flow[i]->rect, b = flow[j]->rect;
                const int a0 = row ? a.x : a.y, a1 = a0 + (row ? a.w : a.h);
                const int b0 = row ? b.x : b.y, b1 = b0 + (row ? b.w : b.h);
                TEST_ASSERT_TRUE_MESSAGE(a1 <= b0 || b1 <= a0 || a0 == a1 || b0 == b1, "siblings overlap on main axis");
            }
        }
    }
    for (const LayoutNode* c : n.children) check_invariants(*c);
}

static void test_random_tree_invariants(void) {
    std::mt19937 rng(1234);
    for (int i = 0; i < 200; i++) {
        Tree t;
        LayoutNode& root = random_tree(t, rng, 0, nullptr);
        compute_layout(root, 40, std::nullopt);
        check_invariants(root);
        std::vector<Rect> first;
        for (const LayoutNode& n : t.nodes) first.push_back(n.rect);
        compute_layout(root, 40, std::nullopt);
        size_t k = 0;
        for (const LayoutNode& n : t.nodes) TEST_ASSERT_TRUE(first[k++] == n.rect);
    }
}

static int g_measures = 0;
static Size counting_measure(int w) {
    g_measures++;
    return {std::min(7, w), 1};
}

/* Natural sizes are memoised per generation: a second layout of an unchanged
 * tree measures nothing again, and a changed generation recomputes. */
static void test_natural_size_memoised_across_layouts(void) {
    Tree t;
    LayoutNode& root = t.add(root10());
    LayoutNode& leaf = t.add({.height = Dim::cells(1)}, &root);
    leaf.measure = counting_measure;
    for (LayoutNode& n : t.nodes) n.gen = next_layout_gen();
    g_measures = 0;
    compute_layout(root, 10, std::nullopt);
    const int first = g_measures;
    TEST_ASSERT_EQUAL_INT(1, first);
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(first, g_measures);
    leaf.gen = next_layout_gen();
    root.gen = next_layout_gen();
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(first + 1, g_measures);
}

/* An unchanged subtree laid out into the same box keeps its children's rects
 * without walking them again. */
static void test_layout_skips_unchanged_subtree(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.direction = FlexDirection::Column}));
    LayoutNode& a = t.add({.height = Dim::cells(1)}, &root);
    a.measure = counting_measure;
    LayoutNode& b = t.add({.height = Dim::cells(1)}, &root);
    for (LayoutNode& n : t.nodes) n.gen = next_layout_gen();
    g_measures = 0;
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(1, g_measures);
    b.style.height = Dim::cells(3);
    b.gen = next_layout_gen();
    root.gen = next_layout_gen();
    compute_layout(root, 10, std::nullopt);
    TEST_ASSERT_EQUAL_INT(1, g_measures);
    assert_rect({0, 0, 10, 1}, a.rect);
    assert_rect({0, 1, 10, 3}, b.rect);
    assert_rect({0, 0, 10, 4}, root.rect);
}

/* Text that overflows a squeezed rect is inside the node's paint bounds, so
 * a clipped ancestor never skips it. */
static void test_paint_bounds_cover_text_overflow(void) {
    Tree t;
    LayoutNode& root = t.add(root10({.direction = FlexDirection::Column, .height = Dim::cells(1)}));
    LayoutNode& leaf = t.add({}, &root);
    leaf.measure = [](int) { return Size{5, 3}; };
    for (LayoutNode& n : t.nodes) n.gen = next_layout_gen();
    compute_layout(root, 10, std::nullopt);
    layout_paint_bounds(root);
    TEST_ASSERT_EQUAL_INT(3, root.paint_h);
    TEST_ASSERT_FALSE(root.escapes);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_grow_equal);
    RUN_TEST(test_grow_ratio_rounds_to_container);
    RUN_TEST(test_space_between);
    RUN_TEST(test_padding_and_border);
    RUN_TEST(test_shrink_by_basis);
    RUN_TEST(test_min_width_freezes);
    RUN_TEST(test_wrap);
    RUN_TEST(test_align_center);
    RUN_TEST(test_column_gap);
    RUN_TEST(test_absolute);
    RUN_TEST(test_text_measure);
    RUN_TEST(test_display_none);
    RUN_TEST(test_percent_floors);
    RUN_TEST(test_tiny_root_never_negative);
    RUN_TEST(test_reverse_and_margins);
    RUN_TEST(test_available_height_fixes_root);
    RUN_TEST(test_row_height_measured_after_shrink);
    RUN_TEST(test_cross_measured_at_flexed_width);
    RUN_TEST(test_auto_width_container_capped_to_available);
    RUN_TEST(test_one_column_bordered_box_consistent);
    RUN_TEST(test_absolute_left_right_height_at_resolved_width);
    RUN_TEST(test_percent_height_of_auto_parent_is_auto);
    RUN_TEST(test_basis_used_for_content_size);
    RUN_TEST(test_min_beats_max);
    RUN_TEST(test_display_none_zeroes_whole_subtree);
    RUN_TEST(test_random_tree_invariants);
    RUN_TEST(test_natural_size_memoised_across_layouts);
    RUN_TEST(test_layout_skips_unchanged_subtree);
    RUN_TEST(test_paint_bounds_cover_text_overflow);
    return UNITY_END();
}
