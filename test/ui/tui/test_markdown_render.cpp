#include "unity.h"
#include "ui/tui/components/markdown.hpp"
#include "ui/tui/testing.hpp"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::string md(const std::string& src) { return render_to_string(Markdown({.source = src}), 40); }

static std::vector<std::string> lines_of(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) out.push_back(l);
    return out;
}

static void test_paragraph_styles(void) {
    TEST_ASSERT_EQUAL_STRING("a b c code d", md("a **b** *c* `code` ~~d~~").c_str());
    CellBuffer c = render_to_cells(Markdown({.source = "a **b** *c* ~~d~~"}), 40);
    TEST_ASSERT_TRUE(c.at(2, 0).style.bold);
    TEST_ASSERT_TRUE(c.at(4, 0).style.italic);
    TEST_ASSERT_TRUE(c.at(6, 0).style.strikethrough);
}

static void test_link(void) {
    TEST_ASSERT_EQUAL_STRING("see docs (https://x.io)", md("see [docs](https://x.io)").c_str());
    TEST_ASSERT_EQUAL_STRING("https://x.io", md("[https://x.io](https://x.io)").c_str());
    CellBuffer c = render_to_cells(Markdown({.source = "[docs](u)"}), 40);
    TEST_ASSERT_TRUE(c.at(0, 0).style.underline);
    TEST_ASSERT_TRUE(c.at(6, 0).style.dim);
}

static void test_heading(void) {
    TEST_ASSERT_EQUAL_STRING("Title\n\nSub", md("# Title\n## Sub\n").c_str());
    CellBuffer c = render_to_cells(Markdown({.source = "# Title\n## Sub\n"}), 40);
    TEST_ASSERT_TRUE(c.at(0, 0).style.underline);
    TEST_ASSERT_FALSE(c.at(0, 2).style.underline);
}

static void test_lists_indent_and_hang(void) {
    TEST_ASSERT_EQUAL_STRING("• a\n  • b\n1. c", md("- a\n  - b\n1. c\n").c_str());
    const std::vector<std::string> l = lines_of(md("- " + std::string(30, 'w') + " " + std::string(30, 'v')));
    TEST_ASSERT_EQUAL(2, l.size());
    TEST_ASSERT_EQUAL_STRING(("  " + std::string(30, 'v')).c_str(), l[1].c_str());
}

static void test_code_fence(void) {
    TEST_ASSERT_EQUAL_STRING("╭─ py\n│ x = 1\n╰─", md("```py\nx = 1\n```\n").c_str());
    CellBuffer c = render_to_cells(Markdown({.source = "```\ns = \"a\nb\"\n```\n"}), 40);
    TEST_ASSERT_TRUE(c.at(2, 2).style.fg == Color::ansi(2));
}

static void test_table_quote_rule(void) {
    const std::string t = md("| a | b |\n|---|--:|\n| 1 | 22 |\n");
    TEST_ASSERT_EQUAL_STRING("┌───┬────┐\n│ a │  b │\n├───┼────┤\n│ 1 │ 22 │\n└───┴────┘", t.c_str());
    TEST_ASSERT_EQUAL_STRING("▎ q\n▎ r", md("> q\n> r\n").c_str());
    const std::vector<std::string> rule = lines_of(md("a\n\n---\n"));
    TEST_ASSERT_EQUAL(3, rule.size());
    std::string full;
    for (int i = 0; i < 40; i++) full += "─";
    TEST_ASSERT_EQUAL_STRING(full.c_str(), rule[2].c_str());
}

static void test_bugs1_fixture(void) {
    std::ifstream f("test/ui/tui/fixtures/markdown/bugs1.md");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string out = md(ss.str());
    bool in_code = false;
    for (const std::string& l : lines_of(out)) {
        if (l.rfind("╭─", 0) == 0) in_code = true;
        if (!in_code) {
            TEST_ASSERT_NULL_MESSAGE(strstr(l.c_str(), "**"), l.c_str());
            TEST_ASSERT_NULL_MESSAGE(strstr(l.c_str(), "##"), l.c_str());
            TEST_ASSERT_NULL_MESSAGE(strchr(l.c_str(), '|'), l.c_str());
        }
        if (l.rfind("╰─", 0) == 0) in_code = false;
    }
    TEST_ASSERT_NOT_NULL(strstr(out.c_str(), "┌"));
    TEST_ASSERT_NOT_NULL(strstr(out.c_str(), "\n• top\n  • nested\n    • deeper\n• back\n"));
}

static void test_table_cells_render_inlines(void) {
    const std::string t = md("| **Name** | `x` |\n|---|---|\n| [a](u) | *i* |\n");
    TEST_ASSERT_NULL(strstr(t.c_str(), "**"));
    TEST_ASSERT_NULL(strchr(t.c_str(), '`'));
    TEST_ASSERT_NULL(strchr(t.c_str(), '['));
    TEST_ASSERT_NOT_NULL(strstr(t.c_str(), "a (u)"));
    CellBuffer c = render_to_cells(Markdown({.source = "| **Name** |\n|---|\n| v |\n"}), 40);
    TEST_ASSERT_TRUE(c.at(2, 1).style.bold);
    TEST_ASSERT_FALSE(c.at(2, 3).style.bold);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_paragraph_styles);
    RUN_TEST(test_link);
    RUN_TEST(test_heading);
    RUN_TEST(test_lists_indent_and_hang);
    RUN_TEST(test_code_fence);
    RUN_TEST(test_table_quote_rule);
    RUN_TEST(test_bugs1_fixture);
    RUN_TEST(test_table_cells_render_inlines);
    return UNITY_END();
}
