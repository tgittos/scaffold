#include "unity.h"
#include "ui/tui/core/root.hpp"
#include "ui/tui/testing.hpp"
#include "vt_screen.hpp"

#include <functional>
#include <string>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_rounded_box(void) {
    Element e = Box({.padding_x = 1, .border = BorderStyle::Round}, {Text({}, "hi")});
    TEST_ASSERT_EQUAL_STRING("╭────╮\n│ hi │\n╰────╯",
                             render_to_string(e, 10).c_str());
}

static void test_truncate_end(void) {
    TEST_ASSERT_EQUAL_STRING("hello w…", render_to_string(Text({.wrap = TextWrap::TruncateEnd}, "hello world"), 8).c_str());
}

static void test_word_wrap_at_width(void) {
    TEST_ASSERT_EQUAL_STRING("the quick\nbrown", render_to_string(Text({}, "the quick brown"), 9).c_str());
}

static void test_nested_span_style_and_token(void) {
    CellBuffer c = render_to_cells(Text({}, {Text({.bold = true}, "a"), Text({.color = "error"}, "b")}), 5);
    TEST_ASSERT_TRUE(c.at(0, 0).style.bold);
    TEST_ASSERT_FALSE(c.at(1, 0).style.bold);
    TEST_ASSERT_TRUE(c.at(1, 0).style.fg == Color::ansi(1));
}

static void test_overflow_hidden_and_scroll(void) {
    auto box = [](BoxProps p) { return Box(p, {Text({.wrap = TextWrap::Hard}, "abcdef")}); };
    TEST_ASSERT_EQUAL_STRING("abc\ndef", render_to_string(box({.width = Dim::cells(3), .overflow = Overflow::Hidden}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("abc", render_to_string(box({.width = Dim::cells(3), .height = Dim::cells(1),
                                                          .overflow = Overflow::Hidden}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("def", render_to_string(box({.width = Dim::cells(3), .height = Dim::cells(1),
                                                          .overflow = Overflow::Hidden, .scroll_y = 1}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("def", render_to_string(box({.width = Dim::cells(3), .height = Dim::cells(1),
                                                          .overflow = Overflow::Hidden, .scroll_y = 9}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("abc", render_to_string(box({.width = Dim::cells(3), .height = Dim::cells(1),
                                                          .overflow = Overflow::Hidden, .scroll_y = -4}), 10).c_str());
}

static void test_background_fills_box(void) {
    CellBuffer c = render_to_cells(Box({.width = Dim::cells(3), .height = Dim::cells(1), .background = "selection"}, {}), 5);
    TEST_ASSERT_TRUE(c.at(2, 0).style.inverse);
}

static void test_box_background_under_text(void) {
    CellBuffer c = render_to_cells(Box({.width = Dim::cells(4), .background = "selection"}, {Text({}, "ab")}), 5);
    TEST_ASSERT_TRUE(c.at(0, 0).style.inverse);
    TEST_ASSERT_TRUE(c.at(3, 0).style.inverse);
}

static Element item(size_t i) { return Text({}, "item" + std::to_string(i)); }

static void test_static_commits_only_new_items(void) {
    MemoryBackend m({20, 10}, {ColorDepth::Ansi16, true});
    test::VtScreen s(20, 10);
    Root root(m, {.clock = [] { return int64_t{0}; }});
    root.render(Box({.direction = FlexDirection::Column}, {Static(2, item), Text({}, "live")}));
    root.pump();
    s.feed(m.bytes);
    const size_t first = m.bytes.size();
    TEST_ASSERT_EQUAL_STRING("item0", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("item1", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("live", s.row(2).c_str());
    root.render(Box({.direction = FlexDirection::Column}, {Static(3, item), Text({}, "live")}));
    root.pump();
    const std::string second = m.bytes.substr(first);
    s.feed(second);
    TEST_ASSERT_TRUE(second.find("item2") != std::string::npos);
    TEST_ASSERT_TRUE(second.find("item0") == std::string::npos);
    TEST_ASSERT_EQUAL_STRING("item2", s.row(2).c_str());
    TEST_ASSERT_EQUAL_STRING("live", s.row(3).c_str());
    TEST_ASSERT_EQUAL_UINT(0, s.errors().size());
}

static std::function<void(int)> g_set;
struct NoProps {
    bool operator==(const NoProps&) const = default;
};
static Element Count(const NoProps&, Hooks& h) {
    auto [n, set] = h.use_state(0);
    g_set = set;
    return Text({}, "n=" + std::to_string(n));
}

static void test_root_updates_screen_after_state_change(void) {
    MemoryBackend m({20, 5}, {ColorDepth::Ansi16, true});
    test::VtScreen s(20, 5);
    Root root(m, {.clock = [] { return int64_t{0}; }});
    root.render(create(Count, NoProps{}));
    root.pump();
    g_set(7);
    root.pump();
    s.feed(m.bytes);
    TEST_ASSERT_EQUAL_STRING("n=7", s.row(0).c_str());
}

static int64_t g_clock = 0;
static Element TickCount(const NoProps&, Hooks& h) {
    auto [n, set] = h.use_state_fn(0);
    h.use_interval(100, [set] { set([](const int& v) { return v + 1; }); });
    return Text({}, "t=" + std::to_string(n));
}

static void test_timer_state_renders_in_same_pump(void) {
    MemoryBackend m({20, 5}, {ColorDepth::Ansi16, true});
    test::VtScreen s(20, 5);
    g_clock = 0;
    Root root(m, {.clock = [] { return g_clock; }});
    root.render(create(TickCount, NoProps{}));
    root.pump();
    g_clock = 100;
    root.pump();
    s.feed(m.bytes);
    TEST_ASSERT_EQUAL_STRING("t=1", s.row(0).c_str());
}

static Element CursorUser(const NoProps&, Hooks& h) {
    h.use_cursor(Point{2, 0});
    return Box({.border = BorderStyle::Single}, {Text({}, "abcd")});
}

static void test_cursor_request_translated_to_screen(void) {
    MemoryBackend m({20, 5}, {ColorDepth::Ansi16, true});
    test::VtScreen s(20, 5);
    Root root(m, {.clock = [] { return int64_t{0}; }});
    root.render(create(CursorUser, NoProps{}));
    root.pump();
    s.feed(m.bytes);
    TEST_ASSERT_TRUE((s.cursor() == Point{3, 1}));
    TEST_ASSERT_TRUE(s.cursor_visible());
}

struct WidthProps {
    bool operator==(const WidthProps&) const = default;
};
static Element WidthProbe(const WidthProps&, Hooks& h) {
    return Box({.width = Dim::pct(100)}, {Text({}, std::to_string(h.use_layout_rect().w))});
}

static void test_layout_rect_settles_before_paint(void) {
    TEST_ASSERT_EQUAL_STRING("7", render_to_string(Box({.width = Dim::cells(7)}, {create(WidthProbe, WidthProps{})}), 20).c_str());
    MemoryBackend backend({20, 3}, {ColorDepth::Ansi16, true});
    Root root(backend, {.clock = [] { return int64_t{0}; }});
    root.render(Box({.width = Dim::cells(9)}, {create(WidthProbe, WidthProps{})}));
    root.pump();
    test::VtScreen vt(20, 3);
    vt.feed(backend.bytes);
    TEST_ASSERT_EQUAL_STRING("9", vt.row(0).c_str());
}

static void test_tabs_measure_as_painted(void) {
    TEST_ASSERT_EQUAL_STRING("x       y", render_to_string(Text({}, "x\ty"), 40).c_str());
    TEST_ASSERT_EQUAL_STRING("        A       B", render_to_string(Text({}, "\tA\tB"), 40).c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_rounded_box);
    RUN_TEST(test_truncate_end);
    RUN_TEST(test_word_wrap_at_width);
    RUN_TEST(test_nested_span_style_and_token);
    RUN_TEST(test_overflow_hidden_and_scroll);
    RUN_TEST(test_background_fills_box);
    RUN_TEST(test_box_background_under_text);
    RUN_TEST(test_static_commits_only_new_items);
    RUN_TEST(test_root_updates_screen_after_state_change);
    RUN_TEST(test_cursor_request_translated_to_screen);
    RUN_TEST(test_timer_state_renders_in_same_pump);
    RUN_TEST(test_layout_rect_settles_before_paint);
    RUN_TEST(test_tabs_measure_as_painted);
    return UNITY_END();
}
