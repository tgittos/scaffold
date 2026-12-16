#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/text_input.hpp"

#include <cstring>
#include <string>
#include <vector>

extern "C" void setUp(void) { tui::History::instance().clear(); }
extern "C" void tearDown(void) {}

using namespace tui;

#define MAKE(...)                                     \
    test::Replay r(TextInput(__VA_ARGS__), {20, 5}); \
    register_text_input_bindings(r.root().keymap())

static void test_submit_clears_and_records_history(void) {
    std::vector<std::string> got;
    MAKE({.on_submit = [&](std::string s) { got.push_back(std::move(s)); }});
    r.keys("hi");
    TEST_ASSERT_EQUAL_STRING("> hi", r.screen().c_str());
    r.keys("\r");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_EQUAL_STRING("hi", got[0].c_str());
    TEST_ASSERT_EQUAL_STRING(">", r.screen().c_str());
    TEST_ASSERT_EQUAL(1, History::instance().size());
    r.keys("\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> hi", r.screen().c_str());
}

static void test_cursor_motion_and_insert(void) {
    MAKE({});
    r.keys("abc");
    r.keys("\x1b[D\x1b[D");
    r.keys("X");
    TEST_ASSERT_EQUAL_STRING("> aXbc", r.screen().c_str());
    TEST_ASSERT_EQUAL(4, r.vt().cursor().x);
    TEST_ASSERT_EQUAL(0, r.vt().cursor().y);
}

static void test_hard_wrap_indents_continuation(void) {
    MAKE({});
    r.keys(std::string(25, 'a'));
    TEST_ASSERT_EQUAL_STRING(("> " + std::string(18, 'a') + "\n  " + std::string(7, 'a')).c_str(), r.screen().c_str());
    TEST_ASSERT_EQUAL(9, r.vt().cursor().x);
    TEST_ASSERT_EQUAL(1, r.vt().cursor().y);
}

static void test_eof_on_empty(void) {
    int eofs = 0;
    MAKE({.on_eof = [&] { eofs++; }});
    r.keys("a\x04");
    TEST_ASSERT_EQUAL(0, eofs);
    r.keys("\x08\x04");
    TEST_ASSERT_EQUAL(1, eofs);
}

static void test_placeholder_dim(void) {
    MAKE({.placeholder = "Ask"});
    TEST_ASSERT_EQUAL_STRING("> Ask", r.screen().c_str());
    TEST_ASSERT_TRUE(r.vt().style_at(2, 0).dim);
    TEST_ASSERT_EQUAL(2, r.vt().cursor().x);
}

static void test_mask(void) {
    MAKE({.mask = U'*'});
    r.keys("pw中");
    TEST_ASSERT_EQUAL_STRING("> ***", r.screen().c_str());
}

static void test_ctrl_j_inserts_newline(void) {
    std::vector<std::string> got;
    MAKE({.on_submit = [&](std::string s) { got.push_back(std::move(s)); }});
    r.keys("a\nb");
    TEST_ASSERT_EQUAL(0, got.size());
    TEST_ASSERT_EQUAL_STRING("> a\n  b", r.screen().c_str());
}

static void test_alt_enter_inserts_newline(void) {
    std::vector<std::string> got;
    MAKE({.on_submit = [&](std::string s) { got.push_back(std::move(s)); }});
    r.keys("a\x1b\rb");
    TEST_ASSERT_EQUAL(0, got.size());
    TEST_ASSERT_EQUAL_STRING("> a\n  b", r.screen().c_str());
}

static void test_paste_normalizes_cr_and_tabs(void) {
    std::vector<std::string> got;
    MAKE({.on_submit = [&](std::string s) { got.push_back(std::move(s)); }});
    r.keys("\x1b[200~one\r\ntwo\rthree\x1b[201~");
    TEST_ASSERT_EQUAL_STRING("> one\n  two\n  three", r.screen().c_str());
    r.keys("\r");
    TEST_ASSERT_EQUAL_STRING("one\ntwo\nthree", got.at(0).c_str());
    r.keys("\x1b[200~a\tb\x1b[201~");
    TEST_ASSERT_EQUAL_STRING("> a       b", r.screen().c_str());
    TEST_ASSERT_EQUAL(11, r.vt().cursor().x);
}

static void test_large_paste_never_submits(void) {
    int submits = 0;
    std::string changed;
    MAKE({.on_submit = [&](std::string) { submits++; },
                   .on_change = [&](const std::string& s) { changed = s; }});
    std::string body;
    for (int i = 0; i < 10000; i++) body += "x\n";
    r.keys("\x1b[200~" + body + "\x1b[201~");
    TEST_ASSERT_EQUAL(0, submits);
    TEST_ASSERT_EQUAL(body.size(), changed.size());
    TEST_ASSERT_EQUAL_STRING("  x\n  x\n  x", r.screen().c_str());
}

static const std::vector<SelectItem> kCommands = {
    {.label = "help", .hint = "Show help"},
    {.label = "model", .hint = "Switch models"},
    {.label = "mode", .hint = "Switch mode"},
};

#define MAKE_COMPLETIONS(...)                                                       \
    test::Replay r(TextInput({.completions = kCommands, __VA_ARGS__}), {30, 6}); \
    register_text_input_bindings(r.root().keymap())

static void test_completions_filter_by_token(void) {
    MAKE_COMPLETIONS();
    r.keys("/");
    TEST_ASSERT_EQUAL_STRING("> /\n❯ /help  Show help\n  /model  Switch models\n  /mode  Switch mode",
                             r.screen().c_str());
    TEST_ASSERT_FALSE(r.vt().style_at(2, 1).dim);
    TEST_ASSERT_TRUE(r.vt().style_at(9, 1).dim);
    r.keys("h");
    TEST_ASSERT_EQUAL_STRING("> /h\n❯ /help  Show help", r.screen().c_str());
    r.keys("\x08zzz");
    TEST_ASSERT_EQUAL_STRING("> /zzz", r.screen().c_str());
}

static void test_tab_completes_highlighted(void) {
    MAKE_COMPLETIONS();
    r.keys("/mo\x1b[B\t");
    TEST_ASSERT_EQUAL_STRING("> /mode", r.screen().c_str());
    TEST_ASSERT_EQUAL(7, r.vt().cursor().x);
    r.keys("\t");
    TEST_ASSERT_EQUAL_STRING("> /mode", r.screen().c_str());
}

static void test_exact_match_is_highlighted(void) {
    MAKE_COMPLETIONS();
    r.keys("/mode");
    TEST_ASSERT_EQUAL_STRING("> /mode\n  /model  Switch models\n❯ /mode  Switch mode", r.screen().c_str());
    r.keys("\t");
    TEST_ASSERT_EQUAL_STRING("> /mode", r.screen().c_str());
}

static void test_up_down_move_highlight_not_history(void) {
    History::instance().add("earlier");
    MAKE_COMPLETIONS();
    r.keys("/\x1b[B\x1b[B\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> /\n  /help  Show help\n❯ /model  Switch models\n  /mode  Switch mode",
                             r.screen().c_str());
}

static void test_recalled_slash_line_shows_no_list(void) {
    History::instance().add("first");
    History::instance().add("/help");
    MAKE_COMPLETIONS();
    r.keys("\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> /help", r.screen().c_str());
    r.keys("\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> first", r.screen().c_str());
}

static void test_escape_dismisses_until_next_edit(void) {
    MAKE_COMPLETIONS();
    r.keys("/m\x1b");
    r.advance(500);
    TEST_ASSERT_EQUAL_STRING("> /m", r.screen().c_str());
    r.keys("o");
    TEST_ASSERT_EQUAL_STRING("> /mo\n❯ /model  Switch models\n  /mode  Switch mode", r.screen().c_str());
}

static void test_no_list_when_searching_or_cursor_not_at_end(void) {
    History::instance().add("/help");
    MAKE_COMPLETIONS();
    r.keys("/h\x1b[D");
    TEST_ASSERT_EQUAL_STRING("> /h", r.screen().c_str());
    r.keys("\x05\x12");
    TEST_ASSERT_NULL(strstr(r.screen().c_str(), "Show help"));
}

static void test_tab_and_up_without_list(void) {
    History::instance().add("earlier");
    MAKE_COMPLETIONS();
    r.keys("hi\t");
    TEST_ASSERT_EQUAL_STRING("> hi", r.screen().c_str());
    r.keys("\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> earlier", r.screen().c_str());
}

static void test_enter_submits_draft_as_typed(void) {
    std::vector<std::string> got;
    MAKE_COMPLETIONS(.on_submit = [&](std::string s) { got.push_back(std::move(s)); });
    r.keys("/he\r");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_EQUAL_STRING("/he", got[0].c_str());
}

static void test_no_completions_renders_plain(void) {
    MAKE({});
    r.keys("/");
    TEST_ASSERT_EQUAL_STRING("> /", r.screen().c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_submit_clears_and_records_history);
    RUN_TEST(test_cursor_motion_and_insert);
    RUN_TEST(test_hard_wrap_indents_continuation);
    RUN_TEST(test_eof_on_empty);
    RUN_TEST(test_placeholder_dim);
    RUN_TEST(test_mask);
    RUN_TEST(test_ctrl_j_inserts_newline);
    RUN_TEST(test_alt_enter_inserts_newline);
    RUN_TEST(test_paste_normalizes_cr_and_tabs);
    RUN_TEST(test_large_paste_never_submits);
    RUN_TEST(test_completions_filter_by_token);
    RUN_TEST(test_tab_completes_highlighted);
    RUN_TEST(test_exact_match_is_highlighted);
    RUN_TEST(test_up_down_move_highlight_not_history);
    RUN_TEST(test_recalled_slash_line_shows_no_list);
    RUN_TEST(test_escape_dismisses_until_next_edit);
    RUN_TEST(test_no_list_when_searching_or_cursor_not_at_end);
    RUN_TEST(test_tab_and_up_without_list);
    RUN_TEST(test_enter_submits_draft_as_typed);
    RUN_TEST(test_no_completions_renders_plain);
    return UNITY_END();
}
