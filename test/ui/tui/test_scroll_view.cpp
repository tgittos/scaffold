#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/scroll_view.hpp"

#include <memory>
#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::vector<Element> rows(int n) {
    std::vector<Element> out;
    for (int i = 0; i < n; i++) out.push_back(Text({}, "row" + std::to_string(i)));
    return out;
}

static std::string span(int from, int to) {
    std::string s;
    for (int i = from; i <= to; i++) s += (i > from ? "\n" : "") + std::string("row") + std::to_string(i);
    return s;
}

static void test_first_render_shows_top(void) {
    test::Replay r(ScrollView({.height = 5}, rows(20)), {20, 8});
    TEST_ASSERT_EQUAL_STRING(span(0, 4).c_str(), r.screen().c_str());
}

static void test_scroll_top_prop(void) {
    test::Replay r(ScrollView({.height = 5, .scroll_top = 3}, rows(20)), {20, 8});
    TEST_ASSERT_EQUAL_STRING(span(3, 7).c_str(), r.screen().c_str());
}

static void test_keys_scroll_when_focused(void) {
    test::Replay r(ScrollView({.height = 5, .focus_id = "log"}, rows(20)), {20, 8});
    register_scroll_bindings(r.root().keymap());
    r.keys("\x1b[6~");
    TEST_ASSERT_EQUAL_STRING(span(5, 9).c_str(), r.screen().c_str());
    r.keys("\x1b[F");
    TEST_ASSERT_EQUAL_STRING(span(15, 19).c_str(), r.screen().c_str());
    r.keys("\x1b[B");
    TEST_ASSERT_EQUAL_STRING(span(15, 19).c_str(), r.screen().c_str());
    r.keys("\x1b[A");
    TEST_ASSERT_EQUAL_STRING(span(14, 18).c_str(), r.screen().c_str());
    r.keys("\x1b[H");
    TEST_ASSERT_EQUAL_STRING(span(0, 4).c_str(), r.screen().c_str());
}

static void test_unfocusable_ignores_keys(void) {
    test::Replay r(ScrollView({.height = 5}, rows(20)), {20, 8});
    register_scroll_bindings(r.root().keymap());
    r.keys("\x1b[6~");
    TEST_ASSERT_EQUAL_STRING(span(0, 4).c_str(), r.screen().c_str());
}

static void test_follow_bottom(void) {
    test::Replay r(ScrollView({.height = 5, .follow_bottom = true, .focus_id = "log"}, rows(20)), {20, 8});
    register_scroll_bindings(r.root().keymap());
    TEST_ASSERT_EQUAL_STRING(span(15, 19).c_str(), r.screen().c_str());
    r.render(ScrollView({.height = 5, .follow_bottom = true, .focus_id = "log"}, rows(25)));
    TEST_ASSERT_EQUAL_STRING(span(20, 24).c_str(), r.screen().c_str());
    r.keys("\x1b[A");
    r.render(ScrollView({.height = 5, .follow_bottom = true, .focus_id = "log"}, rows(30)));
    TEST_ASSERT_EQUAL_STRING(span(19, 23).c_str(), r.screen().c_str());
}

static Element filled(std::vector<Element> content, std::shared_ptr<ScrollMetrics> metrics = nullptr) {
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100), .height = Dim::pct(100)},
               {ScrollView({.height = 0, .follow_bottom = true, .metrics = std::move(metrics)}, std::move(content)),
                Text({}, "prompt")});
}

static test::Replay fullscreen(Element e) { return test::Replay(std::move(e), {20, 8}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen); }

static void test_zero_height_fills_parent(void) {
    test::Replay r = fullscreen(filled(rows(20)));
    TEST_ASSERT_EQUAL_STRING((span(13, 19) + "\nprompt").c_str(), r.screen().c_str());
    r.render(filled(rows(3)));
    TEST_ASSERT_EQUAL_STRING((span(0, 2) + "\n\n\n\n\nprompt").c_str(), r.screen().c_str());
}

static void test_metrics_report_window_and_content(void) {
    auto m = std::make_shared<ScrollMetrics>();
    test::Replay r = fullscreen(filled(rows(20), m));
    TEST_ASSERT_TRUE((m->view == Rect{0, 0, 20, 7}));
    TEST_ASSERT_EQUAL(20, m->content_height());
    r.render(filled(rows(25), m));
    TEST_ASSERT_EQUAL(25, m->content_height());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_zero_height_fills_parent);
    RUN_TEST(test_metrics_report_window_and_content);
    RUN_TEST(test_first_render_shows_top);
    RUN_TEST(test_scroll_top_prop);
    RUN_TEST(test_keys_scroll_when_focused);
    RUN_TEST(test_unfocusable_ignores_keys);
    RUN_TEST(test_follow_bottom);
    return UNITY_END();
}
