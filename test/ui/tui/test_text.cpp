#include "unity.h"
#include "ui/tui/text/text.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::Truncate;
using tui::Wrap;

static void assert_lines(const std::vector<std::string>& expected, const std::vector<std::string>& actual) {
    TEST_ASSERT_EQUAL_UINT(expected.size(), actual.size());
    for (size_t i = 0; i < expected.size(); i++) {
        TEST_ASSERT_EQUAL_STRING(expected[i].c_str(), actual[i].c_str());
    }
}

static void test_cell_width_mixed(void) {
    TEST_ASSERT_EQUAL_INT(5, tui::cell_width("a中\U0001F600\x1b[0m"));
}

static void test_truncate_fits_unchanged(void) {
    TEST_ASSERT_EQUAL_STRING("short", tui::truncate("short", 8).c_str());
}

static void test_truncate_end(void) {
    TEST_ASSERT_EQUAL_STRING("hello w…", tui::truncate("hello world", 8).c_str());
}

static void test_truncate_wide(void) {
    TEST_ASSERT_EQUAL_STRING("中文…", tui::truncate("中文中文", 5).c_str());
    TEST_ASSERT_EQUAL_STRING("中...", tui::truncate("中文中文", 5, Truncate::End, "...").c_str());
    TEST_ASSERT_EQUAL_STRING("...", tui::truncate("中文中文", 4, Truncate::End, "...").c_str());
}

static void test_truncate_start(void) {
    TEST_ASSERT_EQUAL_STRING("…def", tui::truncate("abcdef", 4, Truncate::Start).c_str());
}

static void test_truncate_middle(void) {
    TEST_ASSERT_EQUAL_STRING("ab…gh", tui::truncate("abcdefgh", 5, Truncate::Middle).c_str());
}

static void test_truncate_keeps_dropped_reset(void) {
    TEST_ASSERT_EQUAL_STRING("\x1b[31mred…\x1b[0m", tui::truncate("\x1b[31mredtext\x1b[0m", 4).c_str());
}

static void test_truncate_collapses_dropped_styles_to_one_reset(void) {
    TEST_ASSERT_EQUAL_STRING("\x1b[1mab\u2026\x1b[0m", tui::truncate("\x1b[1mab\x1b[32mcd\x1b[33mef\x1b[0m", 3).c_str());
}

static void test_truncate_tiny_budgets(void) {
    TEST_ASSERT_EQUAL_STRING("", tui::truncate("abc", 0).c_str());
    TEST_ASSERT_EQUAL_STRING("ab", tui::truncate("abcdef", 2, Truncate::End, "...").c_str());
}

static void test_wrap_words(void) {
    assert_lines({"the quick", "brown"}, tui::wrap("the quick brown", 9));
}

static void test_wrap_long_word_hard_breaks(void) {
    assert_lines({"abcd", "efgh", "ij"}, tui::wrap("abcdefghij", 4));
}

static void test_wrap_hard_wide(void) {
    assert_lines({"ab", "中"}, tui::wrap("ab中", 3, Wrap::Hard));
}

static void test_wrap_cluster_wider_than_width(void) {
    assert_lines({"中", "中"}, tui::wrap("中中", 1));
}

static void test_wrap_newlines(void) {
    assert_lines({"a", "", "b"}, tui::wrap("a\n\nb", 10));
    assert_lines({""}, tui::wrap("", 10));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_cell_width_mixed);
    RUN_TEST(test_truncate_fits_unchanged);
    RUN_TEST(test_truncate_end);
    RUN_TEST(test_truncate_wide);
    RUN_TEST(test_truncate_start);
    RUN_TEST(test_truncate_middle);
    RUN_TEST(test_truncate_keeps_dropped_reset);
    RUN_TEST(test_truncate_collapses_dropped_styles_to_one_reset);
    RUN_TEST(test_truncate_tiny_budgets);
    RUN_TEST(test_wrap_words);
    RUN_TEST(test_wrap_long_word_hard_breaks);
    RUN_TEST(test_wrap_hard_wide);
    RUN_TEST(test_wrap_cluster_wider_than_width);
    RUN_TEST(test_wrap_newlines);
    return UNITY_END();
}
