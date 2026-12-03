#include "unity.h"
#include "ui/tui/components/code_block.hpp"
#include "ui/tui/testing.hpp"
#include "ui/tui/text/text.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_string_and_comment(void) {
    HighlightState st;
    const std::vector<HlSpan> s = generic_highlighter("x = \"a\\\"b\" # c", st);
    TEST_ASSERT_EQUAL(2, s.size());
    TEST_ASSERT_TRUE((s[0] == HlSpan{4, 10, "syntax.string"}));
    TEST_ASSERT_TRUE((s[1] == HlSpan{11, 14, "syntax.comment"}));
}

static void test_numbers_outside_identifiers(void) {
    HighlightState st;
    const std::vector<HlSpan> s = generic_highlighter("v2 = 42", st);
    TEST_ASSERT_EQUAL(1, s.size());
    TEST_ASSERT_TRUE((s[0] == HlSpan{5, 7, "syntax.number"}));
    const std::vector<HlSpan> d = generic_highlighter("3.14 // pi", st);
    TEST_ASSERT_TRUE((d[0] == HlSpan{0, 4, "syntax.number"}));
    TEST_ASSERT_TRUE((d[1] == HlSpan{5, 10, "syntax.comment"}));
}

static void test_unterminated_quote_continues(void) {
    HighlightState st;
    generic_highlighter("\"abc", st);
    TEST_ASSERT_EQUAL('"', st.open_quote);
    const std::vector<HlSpan> s = generic_highlighter("def\" 1", st);
    TEST_ASSERT_TRUE((s[0] == HlSpan{0, 4, "syntax.string"}));
    TEST_ASSERT_TRUE((s[1] == HlSpan{5, 6, "syntax.number"}));
    TEST_ASSERT_EQUAL(0, st.open_quote);
}

static void test_registry(void) {
    register_highlighter("py", [](std::string_view, HighlightState&) {
        return std::vector<HlSpan>{{0, 1, "syntax.keyword"}};
    });
    HighlightState st;
    TEST_ASSERT_EQUAL(1, highlighter_for("py")("zzz", st).size());
    TEST_ASSERT_EQUAL(0, highlighter_for("zz")("abc", st).size());
}

static void test_code_block_snapshot(void) {
    const std::string got = render_to_string(CodeBlock({.code = "a\nb", .language = "c", .line_numbers = true}), 20);
    TEST_ASSERT_EQUAL_STRING(
        "╭──────────────────╮\n"
        "│ c                │\n"
        "│ 1 a              │\n"
        "│ 2 b              │\n"
        "╰──────────────────╯",
        got.c_str());
}

static void test_code_block_styles(void) {
    CellBuffer c = render_to_cells(CodeBlock({.code = "x = 1", .language = "c"}), 20);
    TEST_ASSERT_TRUE(c.at(2, 1).style.dim);
    TEST_ASSERT_TRUE(c.at(6, 2).style.fg == Color::ansi(5));
}

static void test_long_line_hard_wraps(void) {
    const std::string got = render_to_string(CodeBlock({.code = std::string(20, 'x')}), 12);
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│ xxxxxxxx │\n│ xxxxxxxx │\n│ xxxx     │"));
}

static void test_apostrophe_in_word_is_not_a_quote(void) {
    HighlightState st;
    TEST_ASSERT_EQUAL(0, generic_highlighter("don't do it", st).size());
    TEST_ASSERT_EQUAL(0, st.open_quote);
}

static void test_trailing_newline_adds_no_line(void) {
    const std::string got = render_to_string(CodeBlock({.code = "a\nb\n", .line_numbers = true}), 20);
    TEST_ASSERT_NULL(strstr(got.c_str(), "3"));
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│ 2 b"));
}

static void test_tabs_stay_inside_the_box(void) {
    const std::string got = render_to_string(CodeBlock({.code = "\t\ty"}), 20);
    size_t start = 0;
    while (start < got.size()) {
        size_t nl = got.find('\n', start);
        if (nl == std::string::npos) nl = got.size();
        TEST_ASSERT_EQUAL(20, cell_width(got.substr(start, nl - start)));
        start = nl + 1;
    }
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "│ y "));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_string_and_comment);
    RUN_TEST(test_numbers_outside_identifiers);
    RUN_TEST(test_unterminated_quote_continues);
    RUN_TEST(test_registry);
    RUN_TEST(test_code_block_snapshot);
    RUN_TEST(test_code_block_styles);
    RUN_TEST(test_long_line_hard_wraps);
    RUN_TEST(test_apostrophe_in_word_is_not_a_quote);
    RUN_TEST(test_trailing_newline_adds_no_line);
    RUN_TEST(test_tabs_stay_inside_the_box);
    return UNITY_END();
}
