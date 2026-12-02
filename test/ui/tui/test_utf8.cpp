#include "unity.h"
#include "ui/tui/text/utf8.hpp"

#include <string_view>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void assert_decodes(std::string_view s, char32_t cp, unsigned len) {
    tui::Utf8Char c = tui::decode_utf8(s, 0);
    TEST_ASSERT_EQUAL_HEX32(cp, c.cp);
    TEST_ASSERT_EQUAL_UINT(len, c.len);
}

static void test_ascii(void)               { assert_decodes("A", 0x41, 1); }
static void test_two_byte(void)            { assert_decodes("\xC3\xA9", 0xE9, 2); }
static void test_three_byte(void)          { assert_decodes("\xE4\xB8\xAD", 0x4E2D, 3); }
static void test_four_byte(void)           { assert_decodes("\xF0\x9F\x98\x80", 0x1F600, 4); }
static void test_lone_continuation(void)   { assert_decodes("\x80", 0xFFFD, 1); }
static void test_overlong(void)            { assert_decodes("\xC0\xAF", 0xFFFD, 1); }
static void test_surrogate(void)           { assert_decodes("\xED\xA0\x80", 0xFFFD, 1); }
static void test_above_max(void)           { assert_decodes("\xF4\x90\x80\x80", 0xFFFD, 1); }
static void test_truncated_sequence(void)  { assert_decodes("\xE4\xB8", 0xFFFD, 1); }

static void test_decodes_at_offset(void) {
    tui::Utf8Char c = tui::decode_utf8("a\xC3\xA9", 1);
    TEST_ASSERT_EQUAL_HEX32(0xE9, c.cp);
    TEST_ASSERT_EQUAL_UINT(2, c.len);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_ascii);
    RUN_TEST(test_two_byte);
    RUN_TEST(test_three_byte);
    RUN_TEST(test_four_byte);
    RUN_TEST(test_lone_continuation);
    RUN_TEST(test_overlong);
    RUN_TEST(test_surrogate);
    RUN_TEST(test_above_max);
    RUN_TEST(test_truncated_sequence);
    RUN_TEST(test_decodes_at_offset);
    return UNITY_END();
}
