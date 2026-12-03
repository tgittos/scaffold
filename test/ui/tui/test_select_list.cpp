#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/select_list.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::vector<SelectItem> fruit(void) {
    return {{"apple", "apple", ""}, {"banana", "banana", ""}, {"cherry", "cherry", ""}};
}

static void test_model_move_and_filter(void) {
    SelectModel m(fruit(), false);
    m.move(1);
    TEST_ASSERT_EQUAL(1, m.visible()[m.highlighted()]);
    m.move(5);
    TEST_ASSERT_EQUAL(2, m.visible()[m.highlighted()]);
    m.move(-9);
    TEST_ASSERT_EQUAL(0, m.highlighted());
    m.set_filter("AN");
    TEST_ASSERT_EQUAL(1, m.visible().size());
    TEST_ASSERT_EQUAL(1, m.visible()[0]);
    TEST_ASSERT_EQUAL_STRING("banana", m.selected_values().at(0).c_str());
    m.set_filter("zzz");
    TEST_ASSERT_EQUAL(0, m.visible().size());
    TEST_ASSERT_EQUAL(0, m.selected_values().size());
}

static void test_model_multi_toggle(void) {
    SelectModel m(fruit(), true);
    m.toggle();
    m.end();
    m.toggle();
    const std::vector<std::string> v = m.selected_values();
    TEST_ASSERT_EQUAL(2, v.size());
    TEST_ASSERT_EQUAL_STRING("apple", v[0].c_str());
    TEST_ASSERT_EQUAL_STRING("cherry", v[1].c_str());
}

#define MAKE(...)                                           \
    test::Replay r(SelectList(__VA_ARGS__), {30, 12});     \
    register_select_bindings(r.root().keymap())

static void test_initial_highlight(void) {
    MAKE({.items = fruit(), .initial = "banana"});
    TEST_ASSERT_EQUAL_STRING("  apple\n❯ banana\n  cherry", r.screen().c_str());
}

static void test_choose_and_cancel(void) {
    std::vector<std::string> got;
    int cancels = 0;
    MAKE({.items = fruit(), .on_select = [&](std::vector<std::string> v) { got = std::move(v); },
          .on_cancel = [&] { cancels++; }});
    TEST_ASSERT_EQUAL_STRING("❯ apple\n  banana\n  cherry", r.screen().c_str());
    r.keys("\x1b[B\r");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_EQUAL_STRING("banana", got[0].c_str());
    r.keys("\x1b");
    r.advance(500);
    TEST_ASSERT_EQUAL(1, cancels);
}

static void test_windowing(void) {
    std::vector<SelectItem> items;
    for (int i = 0; i < 30; i++) items.push_back({"item" + std::to_string(i), "", ""});
    MAKE({.items = items, .max_visible = 5});
    for (int i = 0; i < 7; i++) r.keys("\x1b[B");
    const std::string s = r.screen();
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "❯ item7"));
    TEST_ASSERT_EQUAL(4, std::count(s.begin(), s.end(), '\n'));
}

static void test_filter_no_matches(void) {
    std::vector<std::string> got;
    bool called = false;
    MAKE({.items = fruit(), .filter = true, .on_select = [&](std::vector<std::string> v) { called = true; got = v; }});
    r.keys("zzz");
    TEST_ASSERT_NOT_NULL(strstr(r.screen().c_str(), "no matches"));
    TEST_ASSERT_NOT_NULL(strstr(r.screen().c_str(), "/ zzz"));
    r.keys("\r");
    TEST_ASSERT_FALSE(called);
    r.keys("\x7f\x7f\x7f");
    const std::string s = r.screen();
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "apple"));
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "banana"));
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "cherry"));
}

static void test_multi_marks(void) {
    std::vector<std::string> got;
    MAKE({.items = fruit(), .multi = true, .on_select = [&](std::vector<std::string> v) { got = std::move(v); }});
    r.keys(" \x1b[B\x1b[B \r");
    TEST_ASSERT_NOT_NULL(strstr(r.screen().c_str(), "◉ apple"));
    TEST_ASSERT_NOT_NULL(strstr(r.screen().c_str(), "◯ banana"));
    TEST_ASSERT_EQUAL(2, got.size());
}

static void test_items_change_keeps_filter_and_checks(void) {
    std::vector<SelectItem> items = {{"apple", "", ""}, {"banana", "", ""}};
    MAKE({.items = items, .multi = true, .filter = true});
    r.keys("an");
    r.keys(" ");
    items.push_back({"mango", "", ""});
    r.render(SelectList({.items = items, .multi = true, .filter = true}));
    const std::string s = r.screen();
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "/ an"));
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "◉ banana"));
    TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "◯ mango"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_model_move_and_filter);
    RUN_TEST(test_model_multi_toggle);
    RUN_TEST(test_choose_and_cancel);
    RUN_TEST(test_initial_highlight);
    RUN_TEST(test_windowing);
    RUN_TEST(test_filter_no_matches);
    RUN_TEST(test_multi_marks);
    RUN_TEST(test_items_change_keeps_filter_and_checks);
    return UNITY_END();
}
