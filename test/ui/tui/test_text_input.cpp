#include "unity.h"
#include "replay.hpp"
#include "ui/tui/components/text_input.hpp"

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

static void test_alt_enter_submits_follow_up(void) {
    std::vector<std::string> submitted, follow_ups;
    MAKE({.on_submit = [&](std::string s) { submitted.push_back(std::move(s)); },
          .on_follow_up = [&](std::string s) { follow_ups.push_back(std::move(s)); }});
    r.keys("later\x1b\r");
    TEST_ASSERT_EQUAL(0, submitted.size());
    TEST_ASSERT_EQUAL(1, follow_ups.size());
    TEST_ASSERT_EQUAL_STRING("later", follow_ups[0].c_str());
    TEST_ASSERT_EQUAL_STRING(">", r.screen().c_str());
}

static void test_alt_enter_without_follow_up_handler_submits(void) {
    std::vector<std::string> got;
    MAKE({.on_submit = [&](std::string s) { got.push_back(std::move(s)); }});
    r.keys("x\x1b\r");
    TEST_ASSERT_EQUAL(1, got.size());
    TEST_ASSERT_EQUAL_STRING("x", got[0].c_str());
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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_submit_clears_and_records_history);
    RUN_TEST(test_cursor_motion_and_insert);
    RUN_TEST(test_hard_wrap_indents_continuation);
    RUN_TEST(test_eof_on_empty);
    RUN_TEST(test_placeholder_dim);
    RUN_TEST(test_mask);
    RUN_TEST(test_ctrl_j_inserts_newline);
    RUN_TEST(test_alt_enter_submits_follow_up);
    RUN_TEST(test_alt_enter_without_follow_up_handler_submits);
    RUN_TEST(test_paste_normalizes_cr_and_tabs);
    RUN_TEST(test_large_paste_never_submits);
    return UNITY_END();
}
