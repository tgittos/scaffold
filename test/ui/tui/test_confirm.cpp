#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/confirm.hpp"
#include "ui/tui/components/text_input.hpp"

#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_yes_key(void) {
    std::vector<bool> got;
    test::Replay r(Confirm({.message = "Delete?", .on_answer = [&](bool b) { got.push_back(b); }}), {30, 5});
    TEST_ASSERT_EQUAL_STRING("Delete? (Y/n)", r.screen().c_str());
    r.keys("y");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_TRUE(got[0]);
}

static void test_enter_takes_default_and_escape_says_no(void) {
    std::vector<bool> got;
    test::Replay r(Confirm({.message = "Go?", .default_yes = false, .on_answer = [&](bool b) { got.push_back(b); }}),
                   {30, 5});
    TEST_ASSERT_EQUAL_STRING("Go? (y/N)", r.screen().c_str());
    r.keys("\r");
    r.keys("Y");
    r.keys("\x1b");
    r.advance(500);
    TEST_ASSERT_EQUAL(3, got.size());
    TEST_ASSERT_FALSE(got[0]);
    TEST_ASSERT_TRUE(got[1]);
    TEST_ASSERT_FALSE(got[2]);
}

static void test_traps_focus(void) {
    std::vector<bool> got;
    test::Replay r(Box({.direction = FlexDirection::Column},
                       {TextInput({}), Confirm({.message = "Ok?", .on_answer = [&](bool b) { got.push_back(b); }})}),
                   {30, 5});
    register_text_input_bindings(r.root().keymap());
    r.keys("\t");
    r.keys("n");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_FALSE(got[0]);
    TEST_ASSERT_EQUAL_STRING(">\nOk? (Y/n)", r.screen().c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_yes_key);
    RUN_TEST(test_enter_takes_default_and_escape_says_no);
    RUN_TEST(test_traps_focus);
    return UNITY_END();
}
