#include "unity.h"
#include "ui/tui/components/markdown_parse.hpp"

#include <chrono>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::string read_fixture(const char* name) {
    std::ifstream f(std::string("test/ui/tui/fixtures/markdown/") + name);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void collect(MarkdownStream& m, std::vector<MdBlock>& out) {
    for (MdBlock& b : m.take_stable()) out.push_back(std::move(b));
}

static std::vector<MdBlock> parse_whole(const std::string& src) {
    MarkdownStream m;
    std::vector<MdBlock> out;
    m.append(src);
    collect(m, out);
    m.finish();
    collect(m, out);
    return out;
}

static void assert_split_invariant(const char* name) {
    const std::string src = read_fixture(name);
    TEST_ASSERT_TRUE_MESSAGE(!src.empty(), name);
    const std::vector<MdBlock> whole = parse_whole(src);
    TEST_ASSERT_TRUE(whole.size() > 1);
    for (size_t k = 0; k <= src.size(); k++) {
        MarkdownStream m;
        std::vector<MdBlock> out;
        m.append(std::string_view(src).substr(0, k));
        collect(m, out);
        m.append(std::string_view(src).substr(k));
        collect(m, out);
        m.finish();
        collect(m, out);
        TEST_ASSERT_TRUE_MESSAGE(out == whole, (std::string(name) + " split at " + std::to_string(k)).c_str());
    }
}

static void test_fixtures_split_invariant(void) {
    assert_split_invariant("bugs1.md");
    assert_split_invariant("inline.md");
    assert_split_invariant("edge.md");
    assert_split_invariant("edge_table.md");
}

static Inline text(std::string s) { return {.kind = Inline::Text, .text = std::move(s)}; }

static void test_heading_stability_and_tail(void) {
    MarkdownStream m;
    m.append("# Ti");
    TEST_ASSERT_EQUAL(0, m.take_stable().size());
    const std::optional<MdBlock> t = m.tail();
    TEST_ASSERT_TRUE(t && std::holds_alternative<MdHeading>(*t));
    TEST_ASSERT_TRUE(std::get<MdHeading>(*t).inlines == std::vector<Inline>{text("Ti")});
    m.append("tle\n");
    const std::vector<MdBlock> s = m.take_stable();
    TEST_ASSERT_EQUAL(1, s.size());
    TEST_ASSERT_TRUE((s[0] == MdBlock{MdHeading{1, {text("Title")}}}));
    TEST_ASSERT_FALSE(m.tail().has_value());
}

static void test_paragraph_inlines(void) {
    MarkdownStream m;
    m.append("a **b** c\n");
    TEST_ASSERT_EQUAL(0, m.take_stable().size());
    m.append("\n");
    const std::vector<MdBlock> s = m.take_stable();
    TEST_ASSERT_EQUAL(1, s.size());
    const std::vector<Inline> want = {text("a "), {.kind = Inline::Bold, .children = {text("b")}}, text(" c")};
    TEST_ASSERT_TRUE((s[0] == MdBlock{MdParagraph{want}}));
}

static void test_table_stable_at_next_block(void) {
    MarkdownStream m;
    m.append("| a | b |\n|---|--:|\n| 1 | 2 |\n");
    TEST_ASSERT_EQUAL(0, m.take_stable().size());
    m.append("after\n\n");
    const std::vector<MdBlock> s = m.take_stable();
    TEST_ASSERT_EQUAL(2, s.size());
    const MdTable& t = std::get<MdTable>(s[0]);
    TEST_ASSERT_TRUE((t.header == std::vector<std::string>{"a", "b"}));
    TEST_ASSERT_TRUE((t.align == std::vector<ColAlign>{ColAlign::Left, ColAlign::Right}));
    TEST_ASSERT_TRUE((t.rows == std::vector<std::vector<std::string>>{{"1", "2"}}));
    TEST_ASSERT_TRUE(std::holds_alternative<MdParagraph>(s[1]));
}

static void test_table_without_trailing_newline(void) {
    MarkdownStream m;
    m.append("| a | b |\n|---|---|\n| 1 | 2 |");
    m.finish();
    const std::vector<MdBlock> s = m.take_stable();
    TEST_ASSERT_EQUAL(1, s.size());
    TEST_ASSERT_EQUAL(1, std::get<MdTable>(s[0]).rows.size());
}

static void test_code_fence(void) {
    const std::vector<MdBlock> s = parse_whole("```py\nx = 1\n```\n");
    TEST_ASSERT_EQUAL(3, s.size());
    TEST_ASSERT_TRUE((s[0] == MdBlock{MdCodeLine{"py", "", MdCodeLine::Open}}));
    TEST_ASSERT_TRUE((s[1] == MdBlock{MdCodeLine{"py", "x = 1", MdCodeLine::Body}}));
    TEST_ASSERT_TRUE((s[2] == MdBlock{MdCodeLine{"py", "", MdCodeLine::Close}}));
    const std::vector<MdBlock> open = parse_whole("~~~\nx\n");
    TEST_ASSERT_EQUAL(3, open.size());
    TEST_ASSERT_EQUAL(MdCodeLine::Close, std::get<MdCodeLine>(open[2]).pos);
}

static void test_lists_quotes_rules(void) {
    const std::vector<MdBlock> s = parse_whole("- a\n  - b\n3) c\n> q\n***\n");
    TEST_ASSERT_EQUAL(5, s.size());
    TEST_ASSERT_TRUE((s[0] == MdBlock{MdListItem{0, false, 0, {text("a")}}}));
    TEST_ASSERT_TRUE((s[1] == MdBlock{MdListItem{1, false, 0, {text("b")}}}));
    TEST_ASSERT_TRUE((s[2] == MdBlock{MdListItem{0, true, 3, {text("c")}}}));
    TEST_ASSERT_TRUE((s[3] == MdBlock{MdQuote{{text("q")}}}));
    TEST_ASSERT_TRUE(std::holds_alternative<MdRule>(s[4]));
}

static void test_inline_rules(void) {
    TEST_ASSERT_TRUE((parse_inlines("**open", true) ==
                      std::vector<Inline>{{.kind = Inline::Bold, .children = {text("open")}}}));
    TEST_ASSERT_TRUE((parse_inlines("**open", false) == std::vector<Inline>{text("**open")}));
    TEST_ASSERT_TRUE((parse_inlines("snake_case_name", false) == std::vector<Inline>{text("snake_case_name")}));
    TEST_ASSERT_TRUE((parse_inlines("\\*x\\*", false) == std::vector<Inline>{text("*x*")}));
    TEST_ASSERT_TRUE((parse_inlines("`a*b*`", false) == std::vector<Inline>{{.kind = Inline::Code, .text = "a*b*"}}));
    TEST_ASSERT_TRUE((parse_inlines("~~s~~", false) == std::vector<Inline>{{.kind = Inline::Strike, .children = {text("s")}}}));
    TEST_ASSERT_TRUE((parse_inlines("[t](u)", false) ==
                      std::vector<Inline>{{.kind = Inline::Link, .url = "u", .children = {text("t")}}}));
    TEST_ASSERT_TRUE((parse_inlines("_i_", false) == std::vector<Inline>{{.kind = Inline::Italic, .children = {text("i")}}}));
}

static void test_cr_dropped(void) {
    MarkdownStream m;
    m.append("# A\r\n");
    TEST_ASSERT_TRUE((m.take_stable() == std::vector<MdBlock>{MdHeading{1, {text("A")}}}));
    TEST_ASSERT_EQUAL_STRING("# A\n", m.plain_text().c_str());
}

static void test_gaps(void) {
    const MdBlock li = MdListItem{0, false, 0, {}};
    TEST_ASSERT_EQUAL(0, markdown_gap(li, li));
    TEST_ASSERT_EQUAL(1, markdown_gap(MdParagraph{}, li));
    TEST_ASSERT_EQUAL(0, markdown_gap(MdCodeLine{"", "", MdCodeLine::Open}, MdCodeLine{"", "x", MdCodeLine::Body}));
    TEST_ASSERT_EQUAL(1, markdown_gap(MdCodeLine{"", "", MdCodeLine::Close}, MdCodeLine{"", "", MdCodeLine::Open}));
    TEST_ASSERT_EQUAL(0, markdown_gap(MdQuote{}, MdQuote{}));
}

static void test_adversarial_inlines_are_linear(void) {
    std::string s;
    for (int i = 0; i < 100000; i++) s += " _a";
    const auto start = std::chrono::steady_clock::now();
    parse_inlines(s, true);
    parse_inlines(s, false);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    TEST_ASSERT_LESS_THAN(1000, ms);
}

static void test_flanking_and_triple(void) {
    TEST_ASSERT_TRUE((parse_inlines("2 * 3 * 4", false) == std::vector<Inline>{text("2 * 3 * 4")}));
    TEST_ASSERT_TRUE((parse_inlines("a ** b", true) == std::vector<Inline>{text("a ** b")}));
    const Inline italic{.kind = Inline::Italic, .children = {text("x")}};
    TEST_ASSERT_TRUE((parse_inlines("***x***", false) == std::vector<Inline>{{.kind = Inline::Bold, .children = {italic}}}));
}

static void test_heading_closers_and_rule_variants(void) {
    const std::vector<MdBlock> s = parse_whole("## Title ##\n-----\n* * *\n___\n");
    TEST_ASSERT_EQUAL(4, s.size());
    TEST_ASSERT_TRUE((s[0] == MdBlock{MdHeading{2, {text("Title")}}}));
    for (size_t i = 1; i < 4; i++) TEST_ASSERT_TRUE(std::holds_alternative<MdRule>(s[i]));
}

/* `![alt](media:<view>)` on a line of its own is a media block; anything else
 * that looks close (an http image, an empty or invalid id, extra text on the
 * line, a ref inside a sentence) stays ordinary text. */
static void test_media_ref_lines(void) {
    const std::vector<MdBlock> b = parse_whole("before\n\n![VOO chart](media:chart-1)\n\nafter\n");
    TEST_ASSERT_EQUAL(3, (int)b.size());
    const auto* m = std::get_if<MdMedia>(&b[1]);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_STRING("chart-1", m->view.c_str());
    TEST_ASSERT_EQUAL_STRING("VOO chart", m->title.c_str());

    /* Bare id, no alt text, trimmed. */
    const std::vector<MdBlock> bare = parse_whole("  ![ ](media:web_2.x)  \n");
    const auto* m2 = bare.empty() ? nullptr : std::get_if<MdMedia>(&bare[0]);
    TEST_ASSERT_NOT_NULL(m2);
    TEST_ASSERT_EQUAL_STRING("web_2.x", m2->view.c_str());

    for (const char* text : {"![x](https://example.com/a.png)", "![x](media:)", "![x](media:a b)",
                             "![x](media:chart-1) trailing", "see ![x](media:chart-1)", "![x](media:chart-1"}) {
        const std::vector<MdBlock> p = parse_whole(text);
        TEST_ASSERT_TRUE_MESSAGE(!p.empty() && !std::holds_alternative<MdMedia>(p[0]), text);
    }

    /* A split across appends still parses once the newline arrives. */
    MarkdownStream s;
    s.append("![VOO](media:ch");
    TEST_ASSERT_FALSE(s.tail() && std::holds_alternative<MdMedia>(*s.tail()));
    s.append("art-1)\n");
    const std::vector<MdBlock> out = s.take_stable();
    TEST_ASSERT_EQUAL(1, (int)out.size());
    const auto* m3 = std::get_if<MdMedia>(&out[0]);
    TEST_ASSERT_NOT_NULL(m3);
    TEST_ASSERT_EQUAL_STRING("chart-1", m3->view.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fixtures_split_invariant);
    RUN_TEST(test_heading_stability_and_tail);
    RUN_TEST(test_paragraph_inlines);
    RUN_TEST(test_table_stable_at_next_block);
    RUN_TEST(test_table_without_trailing_newline);
    RUN_TEST(test_code_fence);
    RUN_TEST(test_lists_quotes_rules);
    RUN_TEST(test_inline_rules);
    RUN_TEST(test_cr_dropped);
    RUN_TEST(test_gaps);
    RUN_TEST(test_media_ref_lines);
    RUN_TEST(test_adversarial_inlines_are_linear);
    RUN_TEST(test_flanking_and_triple);
    RUN_TEST(test_heading_closers_and_rule_variants);
    return UNITY_END();
}
