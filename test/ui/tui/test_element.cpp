#include "unity.h"
#include "ui/tui/core/element.hpp"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

struct Props {
    int n = 0;
    Callback<void(int)> on_change;
    bool operator==(const Props&) const = default;
};

static Element component(const Props&, Hooks&) { return Text({}, "x"); }

static void test_padding_precedence(void) {
    LayoutStyle s = to_layout({.padding = 1, .padding_x = 2, .padding_left = 3});
    TEST_ASSERT_TRUE((s.padding == Edges{1, 2, 1, 3}));
}

static void test_border_sides(void) {
    LayoutStyle s = to_layout({.border = BorderStyle::Round, .border_top = false});
    TEST_ASSERT_TRUE((s.border == Edges{0, 1, 1, 1}));
    TEST_ASSERT_TRUE((to_layout({}).border == Edges{}));
}

static void test_gap_shorthand(void) {
    LayoutStyle s = to_layout({.gap = 2, .column_gap = 1});
    TEST_ASSERT_EQUAL_INT(2, s.row_gap);
    TEST_ASSERT_EQUAL_INT(1, s.column_gap);
}

static void test_component_props_compare_through_erasure(void) {
    Element a = create(component, Props{.n = 1});
    Element b = create(component, Props{.n = 1});
    Element c = create(component, Props{.n = 2});
    const auto& da = std::get<ComponentDesc>(a->props);
    const auto& db = std::get<ComponentDesc>(b->props);
    const auto& dc = std::get<ComponentDesc>(c->props);
    TEST_ASSERT_TRUE(da.fn == db.fn);
    TEST_ASSERT_TRUE(da.equal(da.props.get(), db.props.get()));
    TEST_ASSERT_FALSE(da.equal(da.props.get(), dc.props.get()));
}

static void test_set_callbacks_compare_unequal(void) {
    Callback<void()> a = [] {};
    Callback<void()> b = [] {};
    Callback<void()> none;
    TEST_ASSERT_FALSE(a == b);
    TEST_ASSERT_TRUE(none == Callback<void()>{});
}

static void test_callback_invokes_and_defaults(void) {
    int got = 0;
    Callback<void(int)> cb = [&](int v) { got = v; };
    cb(7);
    TEST_ASSERT_EQUAL_INT(7, got);
    Callback<int()> empty;
    TEST_ASSERT_FALSE(static_cast<bool>(empty));
    TEST_ASSERT_EQUAL_INT(0, empty());
}

static void test_nested_text_spans(void) {
    Element t = Text({}, {Text({.bold = true}, "a")});
    TEST_ASSERT_EQUAL_INT((int)NodeKind::Text, (int)t->kind);
    TEST_ASSERT_EQUAL_UINT(1, t->children.size());
    TEST_ASSERT_EQUAL_STRING("a", t->children[0]->text.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_padding_precedence);
    RUN_TEST(test_border_sides);
    RUN_TEST(test_gap_shorthand);
    RUN_TEST(test_component_props_compare_through_erasure);
    RUN_TEST(test_callback_invokes_and_defaults);
    RUN_TEST(test_set_callbacks_compare_unequal);
    RUN_TEST(test_nested_text_spans);
    return UNITY_END();
}
