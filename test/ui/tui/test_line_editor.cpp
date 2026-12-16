#include "unity.h"
#include "ui/tui/components/line_editor.hpp"

#include <chrono>

extern "C" void setUp(void) { tui::History::instance().clear(); }
extern "C" void tearDown(void) {}

using namespace tui;

static void test_word_left_kill_end_yank(void) {
    LineEditor e;
    e.insert("héllo wörld");
    TEST_ASSERT_TRUE(e.apply("input.word_left"));
    TEST_ASSERT_EQUAL(7, e.cursor());
    e.apply("input.kill_end");
    TEST_ASSERT_EQUAL_STRING("héllo ", e.text().c_str());
    e.apply("input.yank");
    TEST_ASSERT_EQUAL_STRING("héllo wörld", e.text().c_str());
}

static void test_consecutive_kills_append(void) {
    LineEditor e;
    e.insert("a b c");
    e.apply("input.kill_word_back");
    e.apply("input.kill_word_back");
    TEST_ASSERT_EQUAL_STRING("a ", e.text().c_str());
    e.apply("input.end");
    e.apply("input.yank");
    TEST_ASSERT_EQUAL_STRING("a b c", e.text().c_str());
}

static void test_kill_word_back_variants(void) {
    LineEditor e;
    e.insert("foo-bar");
    e.apply("input.kill_word_back.word");
    TEST_ASSERT_EQUAL_STRING("foo-", e.text().c_str());
    e.set("foo-bar");
    e.apply("input.kill_word_back");
    TEST_ASSERT_EQUAL_STRING("", e.text().c_str());
}

static void test_yank_pop_rotates(void) {
    LineEditor e;
    e.insert("one");
    e.apply("input.kill_start");
    e.insert("two");
    e.apply("input.kill_start");
    e.apply("input.yank");
    TEST_ASSERT_EQUAL_STRING("two", e.text().c_str());
    e.apply("input.yank_pop");
    TEST_ASSERT_EQUAL_STRING("one", e.text().c_str());
}

static void test_undo_coalesces_inserts(void) {
    LineEditor e;
    e.insert("a");
    e.insert("b");
    e.insert("c");
    e.apply("input.undo");
    TEST_ASSERT_EQUAL_STRING("", e.text().c_str());
    TEST_ASSERT_EQUAL(0, e.cursor());
}

static void test_undo_restores_kill(void) {
    LineEditor e;
    e.insert("abc");
    e.apply("input.kill_start");
    e.apply("input.undo");
    TEST_ASSERT_EQUAL_STRING("abc", e.text().c_str());
    TEST_ASSERT_EQUAL(3, e.cursor());
}

static void test_wide_cluster_motion(void) {
    LineEditor e;
    e.insert("中");
    e.apply("input.left");
    TEST_ASSERT_EQUAL(0, e.cursor());
    e.apply("input.backspace");
    TEST_ASSERT_EQUAL_STRING("中", e.text().c_str());
    e.apply("input.delete");
    TEST_ASSERT_EQUAL_STRING("", e.text().c_str());
}

static void test_transpose(void) {
    LineEditor e;
    e.insert("ab");
    e.apply("input.transpose");
    TEST_ASSERT_EQUAL_STRING("ba", e.text().c_str());
}

static void test_history_navigation(void) {
    History& h = History::instance();
    h.add("one");
    h.add("two");
    LineEditor e;
    e.attach_history(&h);
    e.insert("draft");
    e.apply("input.history_prev");
    TEST_ASSERT_EQUAL_STRING("two", e.text().c_str());
    e.apply("input.history_prev");
    TEST_ASSERT_EQUAL_STRING("one", e.text().c_str());
    e.apply("input.history_prev");
    TEST_ASSERT_EQUAL_STRING("one", e.text().c_str());
    e.insert("!");
    TEST_ASSERT_EQUAL_STRING("one", h.at(0).c_str());
    e.apply("input.history_next");
    e.apply("input.history_next");
    TEST_ASSERT_EQUAL_STRING("draft", e.text().c_str());
}

static void test_history_skips_pending_entries(void) {
    History& h = History::instance();
    h.add("alpha");
    h.add("beta");
    LineEditor e;
    e.attach_history(&h);
    e.skip_history({"beta"});
    e.insert("draft");
    e.apply("input.history_prev");
    TEST_ASSERT_EQUAL_STRING("alpha", e.text().c_str());
    e.apply("input.history_next");
    TEST_ASSERT_EQUAL_STRING("draft", e.text().c_str());
}

static void test_search(void) {
    History& h = History::instance();
    h.add("one");
    h.add("two");
    h.add("bone");
    LineEditor e;
    e.attach_history(&h);
    e.insert("orig");
    e.apply("input.search_back");
    TEST_ASSERT_TRUE(e.searching());
    e.insert("on");
    TEST_ASSERT_EQUAL_STRING("on", e.search_query().c_str());
    TEST_ASSERT_EQUAL_STRING("bone", e.text().c_str());
    e.apply("input.search_back");
    TEST_ASSERT_EQUAL_STRING("one", e.text().c_str());
    e.apply("input.search_cancel");
    TEST_ASSERT_FALSE(e.searching());
    TEST_ASSERT_EQUAL_STRING("orig", e.text().c_str());
}

static void test_search_accepts_on_other_action(void) {
    History& h = History::instance();
    h.add("one");
    LineEditor e;
    e.attach_history(&h);
    e.apply("input.search_back");
    e.insert("on");
    e.apply("input.end");
    TEST_ASSERT_FALSE(e.searching());
    TEST_ASSERT_EQUAL_STRING("one", e.text().c_str());
    TEST_ASSERT_EQUAL(3, e.cursor());
}

static void test_word_motion_on_long_token_is_linear(void) {
    LineEditor e;
    e.insert(std::string(40000, 'x'));
    const auto start = std::chrono::steady_clock::now();
    e.apply("input.word_left");
    e.apply("input.end");
    e.apply("input.kill_word_back");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    TEST_ASSERT_EQUAL_STRING("", e.text().c_str());
    TEST_ASSERT_LESS_THAN(500, ms);
}

static void test_unknown_action(void) {
    LineEditor e;
    TEST_ASSERT_FALSE(e.apply("input.nope"));
}

static void test_bindings_registered(void) {
    Keymap k;
    register_text_input_bindings(k);
    TEST_ASSERT_EQUAL_STRING("input.kill_word_back", k.lookup("input", *Keymap::parse_chord("ctrl+w"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.kill_word_back.word", k.lookup("input", *Keymap::parse_chord("alt+backspace"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.newline", k.lookup("input", *Keymap::parse_chord("alt+enter"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.newline", k.lookup("input", *Keymap::parse_chord("ctrl+j"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.newline", k.lookup("input", *Keymap::parse_chord("shift+enter"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.undo", k.lookup("input", *Keymap::parse_chord("ctrl+_"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.word_left", k.lookup("input", *Keymap::parse_chord("ctrl+left"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.complete", k.lookup("input", *Keymap::parse_chord("tab"))->c_str());
    TEST_ASSERT_EQUAL_STRING("input.dismiss", k.lookup("input", *Keymap::parse_chord("escape"))->c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_word_left_kill_end_yank);
    RUN_TEST(test_consecutive_kills_append);
    RUN_TEST(test_kill_word_back_variants);
    RUN_TEST(test_yank_pop_rotates);
    RUN_TEST(test_undo_coalesces_inserts);
    RUN_TEST(test_undo_restores_kill);
    RUN_TEST(test_wide_cluster_motion);
    RUN_TEST(test_transpose);
    RUN_TEST(test_history_navigation);
    RUN_TEST(test_history_skips_pending_entries);
    RUN_TEST(test_search);
    RUN_TEST(test_search_accepts_on_other_action);
    RUN_TEST(test_word_motion_on_long_token_is_linear);
    RUN_TEST(test_unknown_action);
    RUN_TEST(test_bindings_registered);
    return UNITY_END();
}
