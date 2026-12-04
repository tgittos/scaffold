#include "unity.h"
#include "ui/tui/text/ansi.hpp"

#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::Color;
using tui::Span;
using tui::Style;

static void assert_spans(const std::vector<Span>& expected, const std::vector<Span>& actual) {
    TEST_ASSERT_EQUAL_UINT(expected.size(), actual.size());
    for (size_t i = 0; i < expected.size(); i++) {
        TEST_ASSERT_EQUAL_STRING(expected[i].text.c_str(), actual[i].text.c_str());
        TEST_ASSERT_TRUE(expected[i].style == actual[i].style);
    }
}

static void test_colour_spans(void) {
    Style state;
    assert_spans({{"a", {}}, {"b", {.fg = Color::ansi(1)}}, {"c", {}}},
                 tui::ingest_ansi("a\x1b[31mb\x1b[0mc", state));
}

static void test_state_carries_across_calls(void) {
    Style state;
    tui::ingest_ansi("\x1b[1mX", state);
    assert_spans({{"Y", {.bold = true}}}, tui::ingest_ansi("Y", state));
}

static void test_non_sgr_escapes_dropped(void) {
    Style state;
    assert_spans({{"hi", {}}}, tui::ingest_ansi("\x1b[2Jhi\x1b]0;t\x07", state));
}

static void test_tab_expands_to_stop(void) {
    Style state;
    assert_spans({{"a       b", {}}}, tui::ingest_ansi("a\tb", state));
}

static void test_truecolor(void) {
    Style state;
    assert_spans({{"z", {.fg = Color::rgb(1, 2, 3)}}}, tui::ingest_ansi("\x1b[38;2;1;2;3mz", state));
}

static void test_carriage_return_dropped(void) {
    Style state;
    assert_spans({{"xy", {}}}, tui::ingest_ansi("x\ry", state));
}

static void test_newline_kept_and_tab_column_resets(void) {
    Style state;
    assert_spans({{"abc\n        x", {}}}, tui::ingest_ansi("abc\n\tx", state));
}

static void test_invalid_utf8_replaced(void) {
    Style state;
    assert_spans({{"a\xEF\xBF\xBD", {}}}, tui::ingest_ansi("a\xFF", state));
}

static void test_256_colour_and_partial_reset(void) {
    Style state;
    std::vector<Span> spans = tui::ingest_ansi("\x1b[1;38;5;81mA\x1b[22mB\x1b[39mC", state);
    assert_spans({{"A", {.fg = Color::idx(81), .bold = true}}, {"B", {.fg = Color::idx(81)}}, {"C", {}}}, spans);
}

static Style style_of(const char* s) {
    Style state;
    std::vector<Span> spans = tui::ingest_ansi(s, state);
    TEST_ASSERT_EQUAL_UINT(1, spans.size());
    return spans[0].style;
}

static void test_colon_subparameters_are_one_parameter(void) {
    TEST_ASSERT_TRUE((style_of("\x1b[1;38:2::255:0:0mX") == Style{.fg = Color::rgb(255, 0, 0), .bold = true}));
    TEST_ASSERT_TRUE((style_of("\x1b[38:5:81mX") == Style{.fg = Color::idx(81)}));
    TEST_ASSERT_TRUE((style_of("\x1b[4:3mX") == Style{.underline = true}));
    TEST_ASSERT_TRUE((style_of("\x1b[1;4m\x1b[4:0mX") == Style{.bold = true}));
}

static void test_bad_parameters_change_nothing(void) {
    TEST_ASSERT_TRUE((style_of("\x1b[1;99999999999mX") == Style{.bold = true}));
    TEST_ASSERT_TRUE((style_of("\x1b[31;38mX") == Style{.fg = Color::ansi(1)}));
    TEST_ASSERT_TRUE((style_of("\x1b[38;7;1mX") == Style{.bold = true}));
    TEST_ASSERT_TRUE((style_of("\x1b[31m\x1b[38;5;300mX") == Style{.fg = Color::ansi(1)}));
    TEST_ASSERT_TRUE((style_of("\x1b[58;5;1mX") == Style{}));
    TEST_ASSERT_TRUE((style_of("\x1b[58;2;1;2;3mX") == Style{}));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_colour_spans);
    RUN_TEST(test_state_carries_across_calls);
    RUN_TEST(test_non_sgr_escapes_dropped);
    RUN_TEST(test_tab_expands_to_stop);
    RUN_TEST(test_truecolor);
    RUN_TEST(test_carriage_return_dropped);
    RUN_TEST(test_newline_kept_and_tab_column_resets);
    RUN_TEST(test_invalid_utf8_replaced);
    RUN_TEST(test_256_colour_and_partial_reset);
    RUN_TEST(test_colon_subparameters_are_one_parameter);
    RUN_TEST(test_bad_parameters_change_nothing);
    return UNITY_END();
}
