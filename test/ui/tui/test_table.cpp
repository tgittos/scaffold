#include "unity.h"
#include "ui/tui/components/table.hpp"
#include "ui/tui/testing.hpp"
#include "ui/tui/text/text.hpp"

#include <numeric>
#include <sstream>
#include <string>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_single_border_snapshot(void) {
    const std::string got = render_to_string(Table({.columns = {{.header = "a"}, {.header = "bb"}}, .rows = {{"1", "22"}}}), 20);
    TEST_ASSERT_EQUAL_STRING("┌───┬────┐\n│ a │ bb │\n├───┼────┤\n│ 1 │ 22 │\n└───┴────┘", got.c_str());
}

static void test_header_bold(void) {
    CellBuffer c = render_to_cells(Table({.columns = {{.header = "a"}}, .rows = {{"1"}}}), 20);
    TEST_ASSERT_TRUE(c.at(2, 1).style.bold);
    TEST_ASSERT_FALSE(c.at(2, 3).style.bold);
}

static void test_right_align(void) {
    const std::string got =
        render_to_string(Table({.columns = {{.header = "n", .align = ColAlign::Right}}, .rows = {{"1"}, {"222"}}}), 20);
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│   1 │"));
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│ 222 │"));
}

static void test_round_and_ascii(void) {
    const std::string round =
        render_to_string(Table({.columns = {{.header = "a"}}, .rows = {}, .border = BorderStyle::Round}), 20);
    TEST_ASSERT_EQUAL_STRING("╭───╮\n│ a │\n├───┤\n╰───╯", round.c_str());
    const std::string ascii =
        render_to_string(Table({.columns = {{.header = "a"}}, .rows = {{"1"}}, .border = BorderStyle::Ascii}), 20);
    TEST_ASSERT_EQUAL_STRING("+---+\n| a |\n+---+\n| 1 |\n+---+", ascii.c_str());
}

static void test_no_border_gaps(void) {
    const std::string got = render_to_string(
        Table({.columns = {{.header = "a"}, {.header = "b"}}, .rows = {{"1", "2"}}, .border = BorderStyle::None, .header = false}), 20);
    TEST_ASSERT_EQUAL_STRING("1  2", got.c_str());
}

static void test_widths_shrink_to_available(void) {
    const std::vector<int> w = table_column_widths(
        {.columns = {{.header = "x", .width = Dim::cells(10)}, {.header = "y", .width = Dim::cells(30)}}}, 25);
    TEST_ASSERT_EQUAL(2, w.size());
    TEST_ASSERT_EQUAL(18, w[0] + w[1]);
    TEST_ASSERT_TRUE(w[0] >= 1 && w[1] >= 1);
}

static void test_long_cell_wraps_within_width(void) {
    const std::string got = render_to_string(
        Table({.columns = {{.header = "k"}, {.header = "v"}}, .rows = {{"key", std::string(200, 'x')}}}), 40);
    std::istringstream in(got);
    std::string line;
    int rows = 0;
    while (std::getline(in, line)) {
        TEST_ASSERT_TRUE(cell_width(line) <= 40);
        rows++;
    }
    TEST_ASSERT_TRUE(rows > 6);
}

static void test_short_column_keeps_its_word(void) {
    const std::string got = render_to_string(
        Table({.columns = {{.header = "k"}, {.header = "v"}}, .rows = {{"key", std::string(200, 'x')}}}), 40);
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│ key │"));
}

static void test_ansi_cell_style_spans_wrapped_lines(void) {
    CellBuffer c = render_to_cells(
        Table({.columns = {{.header = "h"}}, .rows = {{"\x1b[31mred red red red red"}}, .header = false}), 14);
    TEST_ASSERT_TRUE(c.at(2, 1).style.fg == Color::ansi(1));
    TEST_ASSERT_TRUE(c.at(2, 2).style.fg == Color::ansi(1));
    TEST_ASSERT_FALSE(c.at(13, 1).style.fg == Color::ansi(1));
}

static void test_tab_cell_fits_border(void) {
    const std::string got = render_to_string(Table({.columns = {{.header = "h"}}, .rows = {{"\tx"}}}), 30);
    std::istringstream in(got);
    std::string line;
    std::getline(in, line);
    const int w = cell_width(line);
    while (std::getline(in, line)) TEST_ASSERT_EQUAL(w, cell_width(line));
}

static void test_nested_table_uses_parent_width(void) {
    const std::string got = render_to_string(
        Box({.width = Dim::cells(20)}, {Table({.columns = {{.header = "name"}, {.header = "notes"}},
                                              .rows = {{"alpha", "the quick brown fox jumps over"}}})}),
        60);
    std::istringstream in(got);
    std::string line;
    while (std::getline(in, line)) TEST_ASSERT_TRUE(cell_width(line) <= 20);
    TEST_ASSERT_NULL(strstr(got.c_str(), "…"));
}

static void test_multiline_cell_natural_width(void) {
    const std::string got = render_to_string(Table({.columns = {{.header = "a"}}, .rows = {{"xx\nyyy"}}}), 20);
    TEST_ASSERT_EQUAL_STRING("┌─────┐\n│ a   │\n├─────┤\n│ xx  │\n│ yyy │\n└─────┘", got.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_multiline_cell_natural_width);
    RUN_TEST(test_single_border_snapshot);
    RUN_TEST(test_header_bold);
    RUN_TEST(test_right_align);
    RUN_TEST(test_round_and_ascii);
    RUN_TEST(test_no_border_gaps);
    RUN_TEST(test_widths_shrink_to_available);
    RUN_TEST(test_long_cell_wraps_within_width);
    RUN_TEST(test_short_column_keeps_its_word);
    RUN_TEST(test_ansi_cell_style_spans_wrapped_lines);
    RUN_TEST(test_tab_cell_fits_border);
    RUN_TEST(test_nested_table_uses_parent_width);
    return UNITY_END();
}
