#include "unity.h"
#include "ui/tui/text/width.hpp"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void test_ascii_is_one(void)             { TEST_ASSERT_EQUAL_INT(1, tui::codepoint_width(U'a')); }
static void test_combining_mark_is_zero(void)   { TEST_ASSERT_EQUAL_INT(0, tui::codepoint_width(0x0301)); }
static void test_zwj_is_zero(void)              { TEST_ASSERT_EQUAL_INT(0, tui::codepoint_width(0x200D)); }
static void test_vs16_is_zero(void)             { TEST_ASSERT_EQUAL_INT(0, tui::codepoint_width(0xFE0F)); }
static void test_cjk_is_two(void)               { TEST_ASSERT_EQUAL_INT(2, tui::codepoint_width(0x4E2D)); }
static void test_emoji_is_two(void)             { TEST_ASSERT_EQUAL_INT(2, tui::codepoint_width(0x1F600)); }
static void test_control_is_zero(void)          { TEST_ASSERT_EQUAL_INT(0, tui::codepoint_width(0x0007)); }
static void test_soft_hyphen_is_one(void)       { TEST_ASSERT_EQUAL_INT(1, tui::codepoint_width(0x00AD)); }
static void test_hangul_medial_is_zero(void)    { TEST_ASSERT_EQUAL_INT(0, tui::codepoint_width(0x1160)); }
static void test_text_default_emoji_is_one(void){ TEST_ASSERT_EQUAL_INT(1, tui::codepoint_width(0x2764)); }

static void test_extended_pictographic(void) {
    TEST_ASSERT_TRUE(tui::is_extended_pictographic(0x2764));
    TEST_ASSERT_FALSE(tui::is_extended_pictographic(0x41));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_ascii_is_one);
    RUN_TEST(test_combining_mark_is_zero);
    RUN_TEST(test_zwj_is_zero);
    RUN_TEST(test_vs16_is_zero);
    RUN_TEST(test_cjk_is_two);
    RUN_TEST(test_emoji_is_two);
    RUN_TEST(test_control_is_zero);
    RUN_TEST(test_soft_hyphen_is_one);
    RUN_TEST(test_hangul_medial_is_zero);
    RUN_TEST(test_text_default_emoji_is_one);
    RUN_TEST(test_extended_pictographic);
    return UNITY_END();
}
