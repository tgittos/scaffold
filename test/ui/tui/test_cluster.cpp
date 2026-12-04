#include "unity.h"
#include "ui/tui/text/cluster.hpp"

#include <string_view>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void assert_cluster(std::string_view s, size_t len, int width) {
    tui::Cluster c = tui::next_cluster(s, 0);
    TEST_ASSERT_EQUAL_UINT(0, c.offset);
    TEST_ASSERT_EQUAL_UINT(len, c.len);
    TEST_ASSERT_EQUAL_INT(width, c.width);
}

static void test_combining_mark_joins_base(void) { assert_cluster("éx", 3, 1); }
static void test_vs16_widens_text_emoji(void)    { assert_cluster("❤️", 6, 2); }
static void test_skin_tone_modifier(void)        { assert_cluster("\U0001F44D\U0001F3FD", 8, 2); }
static void test_zwj_family(void)                { assert_cluster("\U0001F468‍\U0001F469‍\U0001F467", 18, 2); }
static void test_flag_pair(void)                 { assert_cluster("\U0001F1EC\U0001F1E7", 8, 2); }
static void test_csi_escape(void)                { assert_cluster("\x1b[31mX", 5, 0); }
static void test_osc_escape(void)                { assert_cluster("\x1b]8;;u\x07t", 7, 0); }
static void test_unterminated_csi(void)          { assert_cluster("\x1b[", 2, 0); }
static void test_tab_is_control(void)            { assert_cluster("\t", 1, 0); }
static void test_invalid_byte(void)              { assert_cluster("\xFF", 1, 1); }

static void test_escape_never_takes_a_utf8_lead_byte(void) { assert_cluster("\x1b\xC3\xA9", 1, 0); }
static void test_malformed_csi_stops_at_non_ascii(void) {
    assert_cluster("\x1b[\u4E2D", 2, 0);
}

static void test_walks_string(void) {
    std::string_view s = "a中b";
    tui::Cluster c = tui::next_cluster(s, 1);
    TEST_ASSERT_EQUAL_UINT(1, c.offset);
    TEST_ASSERT_EQUAL_UINT(3, c.len);
    TEST_ASSERT_EQUAL_INT(2, c.width);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_combining_mark_joins_base);
    RUN_TEST(test_vs16_widens_text_emoji);
    RUN_TEST(test_skin_tone_modifier);
    RUN_TEST(test_zwj_family);
    RUN_TEST(test_flag_pair);
    RUN_TEST(test_csi_escape);
    RUN_TEST(test_osc_escape);
    RUN_TEST(test_unterminated_csi);
    RUN_TEST(test_tab_is_control);
    RUN_TEST(test_invalid_byte);
    RUN_TEST(test_escape_never_takes_a_utf8_lead_byte);
    RUN_TEST(test_malformed_csi_stops_at_non_ascii);
    RUN_TEST(test_walks_string);
    return UNITY_END();
}
