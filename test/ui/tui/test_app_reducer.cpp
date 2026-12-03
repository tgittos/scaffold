#include "unity.h"
#include "ui/tui/app/state.hpp"

#include <string>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;
using namespace tui::app;

static void run_turn(AppState& s, TurnKind kind) {
    reduce(s, ev::TurnStart{kind, "hi"}, 0);
    reduce(s, ev::TextDelta{"# H\nbo"}, 0);
    reduce(s, ev::TextDelta{"dy"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);
}

static void test_turn_builds_transcript_and_tokens(void) {
    AppState s;
    run_turn(s, TurnKind::User);
    TEST_ASSERT_EQUAL(2, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::UserMessage, s.transcript[0].kind);
    TEST_ASSERT_EQUAL_STRING("hi", s.transcript[0].text.c_str());
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript[1].kind);
    TEST_ASSERT_EQUAL(2, s.transcript[1].blocks.size());
    TEST_ASSERT_TRUE(std::holds_alternative<MdHeading>(s.transcript[1].blocks[0]));
    TEST_ASSERT_TRUE(std::holds_alternative<MdParagraph>(s.transcript[1].blocks[1]));
    TEST_ASSERT_EQUAL(10, s.status.prompt_tokens);
    TEST_ASSERT_EQUAL(5, s.status.completion_tokens);
    TEST_ASSERT_EQUAL(5, s.status.last_response_tokens);
    TEST_ASSERT_FALSE(s.turn.has_value());
}

static void test_unsaved_turn_leaves_tokens(void) {
    AppState s;
    run_turn(s, TurnKind::Unsaved);
    TEST_ASSERT_EQUAL(0, s.status.prompt_tokens);
    TEST_ASSERT_EQUAL(0, s.status.last_response_tokens);
}

static void test_cancel_appends_one_notice(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::TurnEnd{.ok = false, .cancelled = true}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::Notice, s.transcript[0].kind);
    TEST_ASSERT_EQUAL(Level::Warn, s.transcript[0].level);
    TEST_ASSERT_EQUAL_STRING("Cancelled - nothing saved to history.", s.transcript[0].text.c_str());
}

static void test_error_item(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::TurnEnd{.ok = false, .error = "boom"}, 0);
    TEST_ASSERT_EQUAL(ItemKind::Error, s.transcript.back().kind);
    TEST_ASSERT_EQUAL_STRING("boom", s.transcript.back().text.c_str());
}

static void test_tools_group(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolStart{"1", "shell", "ls"}, 100);
    TEST_ASSERT_EQUAL(1, s.tools.size());
    TEST_ASSERT_EQUAL(100, s.tools[0].started_ms);
    reduce(s, ev::ToolProgress{"line"}, 0);
    TEST_ASSERT_EQUAL_STRING("line", s.tools[0].progress.c_str());
    reduce(s, ev::ToolEnd{"1", "shell", true, ""}, 0);
    TEST_ASSERT_EQUAL(0, s.tools.size());
    reduce(s, ev::ToolStart{"2", "read", "a.txt"}, 0);
    reduce(s, ev::ToolEnd{"2", "read", false, "no such file"}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::ToolGroup, s.transcript[0].kind);
    TEST_ASSERT_EQUAL_STRING("✓ shell (ls)\n✗ read (a.txt)\n  └─ Error: no such file", s.transcript[0].text.c_str());
}

static void test_status_and_print(void) {
    AppState s;
    reduce(s, ev::StatusPatch{.model = "gpt", .context_window = 1000,
                              .agents = std::vector<std::pair<std::string, int>>{{"task", 3}}}, 0);
    TEST_ASSERT_EQUAL_STRING("gpt", s.status.model.c_str());
    TEST_ASSERT_EQUAL(1000, s.status.context_window);
    TEST_ASSERT_EQUAL(1, s.status.agents.size());
    s.status.context_known = true;
    reduce(s, ev::StatusPatch{.invalidate_context = true}, 0);
    TEST_ASSERT_FALSE(s.status.context_known);
    reduce(s, ev::Print{false, "a\n"}, 0);
    reduce(s, ev::Print{false, "b\n"}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL_STRING("a\nb", s.transcript[0].text.c_str());
    reduce(s, ev::Queued{{"x"}}, 0);
    TEST_ASSERT_EQUAL(1, s.queued.size());
    reduce(s, ev::OpenView{"memory", ""}, 0);
    TEST_ASSERT_EQUAL_STRING("memory", s.open_view->c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_turn_builds_transcript_and_tokens);
    RUN_TEST(test_unsaved_turn_leaves_tokens);
    RUN_TEST(test_cancel_appends_one_notice);
    RUN_TEST(test_error_item);
    RUN_TEST(test_tools_group);
    RUN_TEST(test_status_and_print);
    return UNITY_END();
}
