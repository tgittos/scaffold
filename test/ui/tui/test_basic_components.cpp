#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/basic.hpp"
#include "ui/tui/testing.hpp"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_spacer_pushes_apart(void) {
    TEST_ASSERT_EQUAL_STRING("a   b", render_to_string(Box({.width = Dim::pct(100)}, {Text({}, "a"), Spacer(), Text({}, "b")}), 5).c_str());
}

static void test_newline_adds_blank_row(void) {
    TEST_ASSERT_EQUAL_STRING("a\n\nb", render_to_string(Box({.direction = FlexDirection::Column}, {Text({}, "a"), Newline(), Text({}, "b")}), 3).c_str());
}

static void test_spinner_pulses(void) {
    test::Replay r(Spinner({.label = "work"}), {20, 3});
    TEST_ASSERT_EQUAL_STRING("● work", r.screen().c_str());
    TEST_ASSERT_FALSE(r.vt().style_at(0, 0).dim);
    TEST_ASSERT_TRUE(r.vt().style_at(0, 0).fg == Color::ansi(6));
    r.advance(300);
    TEST_ASSERT_TRUE(r.vt().style_at(0, 0).dim);
    r.advance(300);
    TEST_ASSERT_FALSE(r.vt().style_at(0, 0).dim);
}

static void test_progress_blocks(void) {
    TEST_ASSERT_EQUAL_STRING("██", render_to_string(ProgressBar({.value = 1, .total = 2, .width = Dim::cells(4)}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("█▎", render_to_string(ProgressBar({.value = 1, .total = 3, .width = Dim::cells(4)}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("███", render_to_string(ProgressBar({.value = 5, .total = 2, .width = Dim::cells(3)}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("##--", render_to_string(ProgressBar({.value = 1, .total = 2, .width = Dim::cells(4), .ascii = true}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("##-- 50%", render_to_string(ProgressBar({.value = 1, .total = 2, .width = Dim::cells(4), .ascii = true, .label = "50%"}), 10).c_str());
    TEST_ASSERT_EQUAL_STRING("████████         50%", render_to_string(ProgressBar({.value = 1, .total = 2, .label = "50%"}), 20).c_str());
    TEST_ASSERT_EQUAL_STRING("█████████████▌   85%", render_to_string(ProgressBar({.value = 0.85, .total = 1, .label = "85%"}), 20).c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_spacer_pushes_apart);
    RUN_TEST(test_newline_adds_blank_row);
    RUN_TEST(test_spinner_pulses);
    RUN_TEST(test_progress_blocks);
    return UNITY_END();
}
