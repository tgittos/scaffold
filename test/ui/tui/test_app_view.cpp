#include "unity.h"
#include "ui/tui/app/view.hpp"
#include "replay.hpp"
#include "ui/tui/components/text_input.hpp"
#include "ui/tui/components/select_list.hpp"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/media/kitty_graphics.hpp"
#include "ui/tui/testing.hpp"
#include "ui/tui/text/text.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <sstream>
#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;
using namespace tui::app;

static std::string view(const AppState& st, int cols = 60, int rows = 20) {
    Scheduler sched([] { return int64_t{0}; });
    Store<AppState> store(sched, st);
    return render_to_string(create(App, AppProps{.store = &store}), cols, rows);
}

static std::string view_non_interactive(const AppState& st, int cols = 60, int rows = 20) {
    Scheduler sched([] { return int64_t{0}; });
    Store<AppState> store(sched, st);
    return render_to_string(create(App, AppProps{.store = &store, .interactive = false}), cols, rows);
}

static std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string l; std::getline(in, l);) out.push_back(l);
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

static AppState with_status(void) {
    AppState s;
    s.status.model = "gpt-x";
    s.status.context_window = 1000;
    s.status.prompt_tokens = 500;
    return s;
}

static void test_footer_text(void) {
    Status st = with_status().status;
    TEST_ASSERT_EQUAL_STRING("50.0%/1.0k  gpt-x", footer_right(st).c_str());
    st.last_response_tokens = 5;
    st.completion_tokens = 20;
    TEST_ASSERT_EQUAL_STRING("  └ 5 tokens       520 session", footer_left(st, false).c_str());
    TEST_ASSERT_EQUAL_STRING("● Working...", footer_left(st, true).c_str());
    TEST_ASSERT_EQUAL_STRING("", footer_agents(st).c_str());
    st.agents = {{"build the thing", 4}};
    TEST_ASSERT_EQUAL_STRING("  └ 5 tokens       520 session", footer_left(st, false).c_str());
    TEST_ASSERT_EQUAL_STRING("  1 agent: build the thing (4s)", footer_agents(st).c_str());
    st.agents = {{"review", 134}, {"fix", 3600}};
    TEST_ASSERT_EQUAL_STRING("  2 agents: review (2m14s), fix (60m00s)", footer_agents(st).c_str());
    st.agents = {{"sleep 30", 3, true}};
    TEST_ASSERT_EQUAL_STRING("  1 task: sleep 30 (3s)", footer_agents(st).c_str());
    st.agents = {{"review", 5}, {"make test", 61, true}, {"sleep 30", 3, true}};
    TEST_ASSERT_EQUAL_STRING("  1 agent, 2 tasks: review (5s), make test (1m01s), sleep 30 (3s)",
                             footer_agents(st).c_str());
    TEST_ASSERT_EQUAL_STRING("", footer_right(Status{}).c_str());
    Status plugged = with_status().status;
    plugged.plugins = "seg-a  seg-b";
    TEST_ASSERT_EQUAL_STRING("seg-a  seg-b  50.0%/1.0k  gpt-x", footer_right(plugged).c_str());
    Status only;
    only.plugins = "seg-a";
    TEST_ASSERT_EQUAL_STRING("seg-a", footer_right(only).c_str());
}

static void test_idle_prompt_and_footer(void) {
    std::vector<std::string> l = lines(view(with_status()));
    TEST_ASSERT_EQUAL(2, l.size());
    TEST_ASSERT_EQUAL_STRING(">", l[0].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[1].c_str(), "50.0%/1.0k  gpt-x"));

    AppState s = with_status();
    s.status.last_response_tokens = 5;
    l = lines(view(s));
    TEST_ASSERT_EQUAL(4, l.size());
    TEST_ASSERT_NOT_NULL(strstr(l[0].c_str(), "└ 5 tokens"));
    TEST_ASSERT_NULL(strstr(l[0].c_str(), "gpt-x"));
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[2].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[3].c_str(), "gpt-x"));

    s.status.agents = {{"review", 25}};
    l = lines(view(s));
    TEST_ASSERT_EQUAL(5, l.size());
    TEST_ASSERT_NOT_NULL(strstr(l[0].c_str(), "└ 5 tokens"));
    /* The blank row sits before the agents line, so the agents line rests
     * directly on top of the prompt. */
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "1 agent: review (25s)"));
    TEST_ASSERT_EQUAL_STRING(">", l[3].c_str());
}

/* Running subagents and background tasks are listed while a turn runs too,
 * a blank row below the activity row and resting on the prompt. */
static void test_agents_row_while_busy(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
    s.status.agents = {{"review", 25}, {"make test", 61, true}};

    std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL(7, l.size());
    TEST_ASSERT_EQUAL_STRING("> q", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "Working..."));
    TEST_ASSERT_EQUAL_STRING("", l[3].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[4].c_str(), "1 agent, 1 task: review (25s), make test (1m01s)"));
    TEST_ASSERT_EQUAL_STRING(">", l[5].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[6].c_str(), "gpt-x"));

    /* A running tool's row replaces the activity row; the agents line stays. */
    reduce(s, ev::ToolStart{"1", "shell", "ls"}, 0);
    l = lines(view(s));
    TEST_ASSERT_EQUAL(7, l.size());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "shell (ls) 0s"));
    TEST_ASSERT_NULL(strstr(l[2].c_str(), "Working..."));
    TEST_ASSERT_EQUAL_STRING("", l[3].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[4].c_str(), "1 agent, 1 task: review (25s), make test (1m01s)"));
    TEST_ASSERT_EQUAL_STRING(">", l[5].c_str());

    /* Nothing running: no agents row, busy or idle. */
    s.status.agents.clear();
    l = lines(view(s));
    for (const std::string& row : l) {
        TEST_ASSERT_NULL(strstr(row.c_str(), "agent"));
        TEST_ASSERT_NULL(strstr(row.c_str(), "task"));
    }
    reduce(s, ev::ToolEnd{"1", "shell", true, ""}, 0);
    l = lines(view(s));
    TEST_ASSERT_EQUAL(8, l.size());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "\u2713 shell"));
    TEST_ASSERT_NOT_NULL(strstr(l[4].c_str(), "Working..."));
    TEST_ASSERT_EQUAL_STRING("", l[5].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[6].c_str());
}

static void test_non_interactive_renders_no_prompt(void) {
    /* Idle: no prompt, footer still renders. */
    const std::vector<std::string> idle = lines(view_non_interactive(with_status()));
    for (const std::string& row : idle) TEST_ASSERT_TRUE(row != ">");
    TEST_ASSERT_NOT_NULL(strstr(idle.back().c_str(), "gpt-x"));
    /* Busy: the user message and activity row still render, still no prompt. */
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
    const std::vector<std::string> busy = lines(view_non_interactive(s));
    TEST_ASSERT_EQUAL_STRING("> q", busy[0].c_str());
    bool saw_working = false;
    for (const std::string& row : busy) {
        TEST_ASSERT_TRUE(row != ">");
        if (row.find("Working") != std::string::npos) saw_working = true;
    }
    TEST_ASSERT_TRUE(saw_working);
}

static void test_streaming_tail(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
    reduce(s, ev::TextDelta{"done para\n\nstill go"}, 0);
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("> q", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING("done para", l[2].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[3].c_str());
    TEST_ASSERT_EQUAL_STRING("still go", l[4].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[5].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[6].c_str(), "Working..."));
}

static void test_busy_footer_gap_below_any_row(void) {
    const std::vector<std::pair<const char*, std::vector<Event>>> cases = {
        {"nothing streaming", {ev::TurnStart{TurnKind::User, "q"}}},
        {"thinking tail", {ev::TurnStart{TurnKind::User, "q"}, ev::ThinkingDelta{"hmm"}}},
        {"answer tail", {ev::TurnStart{TurnKind::User, "q"}, ev::TextDelta{"part"}}},
    };
    for (const auto& [name, events] : cases) {
        AppState s = with_status();
        for (const Event& e : events) reduce(s, e, 0);
        const std::vector<std::string> l = lines(view(s));
        size_t y = 0;
        while (y < l.size() && l[y].find("Working...") == std::string::npos) y++;
        TEST_ASSERT_TRUE_MESSAGE(y > 0 && y < l.size(), name);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("", l[y - 1].c_str(), name);
        TEST_ASSERT_TRUE_MESSAGE(y >= 2 && !l[y - 2].empty(), name);
    }
}

static void test_tool_row(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolStart{"1", "shell", "ls -la"}, -3000);
    TEST_ASSERT_NOT_NULL(strstr(view(s).c_str(), "● shell (ls -la) 3s"));
}

/* Args too long for the row are cut; the tool name and timer stay on one line. */
static void test_tool_row_long_args_keep_name_and_timer(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolStart{"1", "shell", std::string(80, 'x')}, -123000);
    bool found = false;
    for (const std::string& l : lines(view(s, 40))) {
        TEST_ASSERT_NOT_EQUAL(0, l.compare(0, 5, "shell"));
        if (l.rfind("● shell (", 0) == 0) {
            found = true;
            TEST_ASSERT_EQUAL_STRING("123s", l.substr(l.size() - 4).c_str());
        }
    }
    TEST_ASSERT_TRUE(found);
}

static void test_live_rows_gap_below_transcript(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
    std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("> q", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "Working..."));

    reduce(s, ev::ToolStart{"1", "shell", ""}, 0);
    l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "● shell"));
    TEST_ASSERT_EQUAL_STRING("", l[3].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[4].c_str());

    reduce(s, ev::ToolEnd{"1", "shell", true, ""}, 0);
    reduce(s, ev::ToolStart{"2", "shell", ""}, 0);
    l = lines(view(s));
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "✓ shell"));
    TEST_ASSERT_NOT_NULL(strstr(l[3].c_str(), "● shell"));
}

static void test_idle_footer_hangs_off_answer(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::TextDelta{"a"}, 0);
    reduce(s, ev::TurnEnd{}, 0);
    s.status.last_response_tokens = 5;
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("a", l[0].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[1].c_str(), "└ 5 tokens"));
}

static void test_prompt_gap_below_output(void) {
    AppState s = with_status();
    reduce(s, ev::Print{false, "Resumed session"}, 0);
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("Resumed session", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[2].c_str());
}

static void test_queued_above_prompt(void) {
    AppState s = with_status();
    s.queued = {"next thing"};
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("> next thing  · queued", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[2].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[3].c_str(), "gpt-x"));
}

static void test_steering_above_queued(void) {
    AppState s = with_status();
    s.steering = {"now"};
    s.queued = {"later"};
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("> now  · steering", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("> later  · queued", l[1].c_str());
}

static void test_pending_below_activity_row(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
    s.steering = {"now"};
    const std::vector<std::string> l = lines(view(s));
    TEST_ASSERT_EQUAL_STRING("> q", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "Working..."));
    TEST_ASSERT_EQUAL_STRING("", l[3].c_str());
    TEST_ASSERT_EQUAL_STRING("> now  · steering", l[4].c_str());
    TEST_ASSERT_EQUAL_STRING("", l[5].c_str());
    TEST_ASSERT_EQUAL_STRING(">", l[6].c_str());
}

static void test_narrow_status_keeps_model(void) {
    AppState s = with_status();
    s.status.model = "a-very-long-model-name-for-the-test";
    const std::vector<std::string> l = lines(view(s, 30));
    TEST_ASSERT_EQUAL(2, l.size());
    TEST_ASSERT_NOT_NULL(strstr(l[1].c_str(), "model-name-for-the-test"));
    TEST_ASSERT_EQUAL(30, cell_width(l[1]));
}

struct SpacingCase {
    const char* name;
    std::vector<Event> events;
    const char* expected;
};

static void test_spacing_matrix(void) {
    const std::vector<SpacingCase> cases = {
        {"thinking then answer",
         {ev::TurnStart{TurnKind::User, ""}, ev::ThinkingDelta{"hmm"}, ev::TextDelta{"answer"}, ev::TurnEnd{}},
         "hmm\n\nanswer"},
        {"answer, tool, answer",
         {ev::TurnStart{TurnKind::User, ""}, ev::TextDelta{"a"}, ev::RoundEnd{}, ev::ToolStart{"1", "t", ""},
          ev::ToolEnd{"1", "t", true, ""}, ev::ToolStart{"2", "u", ""}, ev::ToolEnd{"2", "u", true, ""},
          ev::TextDelta{"b"}, ev::TurnEnd{}},
         "a\n\n✓ t\n✓ u\n\nb"},
        {"notice mid-stream",
         {ev::TurnStart{TurnKind::User, ""}, ev::TextDelta{"x\n\n"}, ev::Notice{Level::Warn, "careful"},
          ev::TextDelta{"y"}, ev::TurnEnd{}},
         "x\n\ncareful\n\ny"},
        {"cancel",
         {ev::TurnStart{TurnKind::User, "go"}, ev::TextDelta{"part"}, ev::TurnEnd{.ok = false, .cancelled = true}},
         "> go\n\npart\n\nCancelled - nothing saved to history."},
    };
    for (const SpacingCase& c : cases) {
        AppState s;
        for (const Event& e : c.events) reduce(s, e, 0);
        std::string got = view(s);
        const size_t prompt = got.rfind("\n\n>");
        if (prompt != std::string::npos) got.erase(prompt);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(c.expected, got.c_str(), c.name);
    }
}

static void test_prompt_keeps_input_when_rows_change(void) {
    test::Replay r(Text({}, ""), {60, 10});
    Store<AppState> store(r.root().scheduler(), with_status());
    register_text_input_bindings(r.root().keymap());
    r.render(create(App, AppProps{.store = &store}));
    r.keys("abc");
    store.dispatch([](AppState& s) {
        reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
        reduce(s, ev::ToolStart{"1", "shell", "ls"}, 0);
        s.queued = {"later"};
    });
    r.advance(0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(r.screen().c_str(), "> abc"), r.screen().c_str());
}

static int64_t cpu_ns(void) {
    timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return int64_t{ts.tv_sec} * 1000000000 + ts.tv_nsec;
}

/* Best-of-three CPU time to render `lines` lines; CPU time excludes scheduling delay from other processes. */
static int64_t render_cpu_ns(int lines) {
    AppState s;
    std::string text;
    for (int i = 0; i < lines; i++) text += "line " + std::to_string(i) + "\n";
    reduce(s, ev::Print{false, text}, 0);
    int64_t best = INT64_MAX;
    for (int run = 0; run < 3; run++) {
        const int64_t start = cpu_ns();
        const std::string out = view(s, 60, 20);
        best = std::min(best, cpu_ns() - start);
        TEST_ASSERT_NOT_NULL(strstr(out.c_str(), ("line " + std::to_string(lines - 1)).c_str()));
    }
    return best;
}

/* Linear rendering scales 4x with 4x the lines; quadratic scales 16x. */
static void test_long_text_item_renders_linearly(void) {
    const int64_t small = render_cpu_ns(5000);
    const int64_t large = render_cpu_ns(20000);
    TEST_ASSERT_LESS_THAN_MESSAGE(8 * std::max<int64_t>(small, 1000000), large, "rendering is super-linear in line count");
}

static void test_table_item_snapshot(void) {
    AppState s;
    s.transcript.push_back({.kind = ItemKind::Table,
                            .table = TableProps{.columns = {{.header = "ID"}, {.header = "Name"}},
                                                .rows = {{"1", "alpha"}, {"2", "beta"}}}});
    const std::vector<std::string> l = lines(view(s, 80));
    const std::vector<std::string> want = {"┌────┬───────┐", "│ ID │ Name  │", "├────┼───────┤",
                                           "│ 1  │ alpha │", "│ 2  │ beta  │", "└────┴───────┘"};
    TEST_ASSERT_TRUE(l.size() > want.size());
    for (size_t i = 0; i < want.size(); i++) TEST_ASSERT_EQUAL_STRING(want[i].c_str(), l[i].c_str());
}

static AppState with_choice(void) {
    AppState s;
    reduce(s, ev::OpenChoice{{"Model", {{"simple: gpt-a (active)", "simple", ""}, {"high: gpt-b", "high", ""}}}}, 0);
    return s;
}

static void test_choice_replaces_prompt(void) {
    const std::string got = view(with_choice(), 60, 10);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(got.c_str(), "Model"), got.c_str());
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "simple: gpt-a (active)"));
    TEST_ASSERT_NOT_NULL(strstr(got.c_str(), "high: gpt-b"));
    TEST_ASSERT_NULL_MESSAGE(strstr(got.c_str(), "> "), got.c_str());

    AppState s = with_choice();
    s.status = with_status().status;
    const std::vector<std::string> l = lines(view(s, 60, 10));
    TEST_ASSERT_EQUAL_STRING("Model", l[0].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l.back().c_str(), "gpt-x"));
}

static void test_choice_title_lines_and_hints(void) {
    AppState s;
    reduce(s, ev::OpenChoice{{"Sign in to docs\nOpen https://as.test/authorize?x=1",
                              {{"Cancel sign-in", "cancel", "Esc works too"}}}}, 0);
    const std::vector<std::string> l = lines(view(s, 70, 10));
    TEST_ASSERT_EQUAL_STRING("Sign in to docs", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("Open https://as.test/authorize?x=1", l[1].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[2].c_str(), "Cancel sign-in  Esc works too"));
}

static void test_choice_picks_and_cancels(void) {
    test::Replay r(Text({}, ""), {60, 10});
    Store<AppState> store(r.root().scheduler(), with_choice());
    register_text_input_bindings(r.root().keymap());
    register_select_bindings(r.root().keymap());
    std::string picked;
    int cancelled = 0;
    r.render(create(App, AppProps{.store = &store,
                                  .on_choose = [&](std::string v) { picked = v; },
                                  .on_choose_cancel = [&] { cancelled++; }}));
    r.keys("\x1b[B\r");
    TEST_ASSERT_EQUAL_STRING("high", picked.c_str());
    r.keys("\x1b");
    r.advance(500);
    TEST_ASSERT_EQUAL(1, cancelled);
    store.dispatch([](AppState& s) { reduce(s, ev::CloseChoice{}, 0); });
    r.advance(0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(r.screen().c_str(), ">"), r.screen().c_str());
}

static const std::vector<SelectItem> kSlash = {{.label = "help", .hint = "Show help"},
                                               {.label = "model", .hint = "Switch models"}};

static void test_prompt_lists_completions_above_status(void) {
    test::Replay r(Text({}, ""), {60, 10});
    Store<AppState> store(r.root().scheduler(), with_status());
    register_text_input_bindings(r.root().keymap());
    r.render(create(App, AppProps{.store = &store, .completions = kSlash}));
    r.keys("/");
    const std::vector<std::string> l = lines(r.screen());
    TEST_ASSERT_EQUAL_MESSAGE(4, l.size(), r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("> /", l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("❯ /help  Show help", l[1].c_str());
    TEST_ASSERT_EQUAL_STRING("  /model  Switch models", l[2].c_str());
    TEST_ASSERT_NOT_NULL(strstr(l[3].c_str(), "gpt-x"));
}

static void test_completions_fit_short_terminal(void) {
    test::Replay r(Text({}, ""), {60, 6});
    Store<AppState> store(r.root().scheduler(), with_status());
    register_text_input_bindings(r.root().keymap());
    std::vector<SelectItem> many;
    for (const char* name : {"a1", "a2", "a3", "a4", "a5", "a6"}) many.push_back({.label = name});
    r.render(create(App, AppProps{.store = &store, .completions = many}));
    r.keys("/");
    const std::string got = r.screen();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(got.c_str(), "> /"), got.c_str());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(got.c_str(), "gpt-x"), got.c_str());
}

static void test_choice_shows_no_completions(void) {
    test::Replay r(Text({}, ""), {60, 10});
    Store<AppState> store(r.root().scheduler(), with_choice());
    register_text_input_bindings(r.root().keymap());
    register_select_bindings(r.root().keymap());
    r.render(create(App, AppProps{.store = &store, .completions = kSlash}));
    r.keys("/");
    TEST_ASSERT_NULL_MESSAGE(strstr(r.screen().c_str(), "Show help"), r.screen().c_str());
}

static Color user_bg(void) { return *theme_default().token("user_message_bg").bg; }

/* Every row of a user message, wrapped and blank ones included, carries the
 * band across the full width; agent output does not. */
static void test_user_message_band_spans_rows(void) {
    AppState s = with_status();
    reduce(s, ev::TurnStart{TurnKind::User, "hi\n\nalpha beta gamma delta"}, 0);
    reduce(s, ev::TextDelta{"answer\n\n"}, 0);
    Scheduler sched([] { return int64_t{0}; });
    Store<AppState> store(sched, s);
    const CellBuffer c = render_to_cells(create(App, AppProps{.store = &store}), 12);
    TEST_ASSERT_EQUAL_STRING("> hi", c.row_text(0).c_str());
    TEST_ASSERT_EQUAL_STRING(">", c.row_text(1).c_str());
    TEST_ASSERT_EQUAL_STRING("> alpha beta", c.row_text(2).c_str());
    TEST_ASSERT_EQUAL_STRING("gamma delta", c.row_text(3).c_str());
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < c.width(); x++) {
            const std::string at = std::to_string(x) + "," + std::to_string(y);
            TEST_ASSERT_TRUE_MESSAGE(c.at(x, y).style.bg == user_bg(), at.c_str());
        }
    }
    TEST_ASSERT_TRUE(c.at(0, 0).style.fg == *theme_default().token("prompt").fg);
    TEST_ASSERT_EQUAL_STRING("", c.row_text(4).c_str());
    TEST_ASSERT_TRUE(c.at(0, 4).style.bg == Color{});
    TEST_ASSERT_EQUAL_STRING("answer", c.row_text(5).c_str());
    TEST_ASSERT_TRUE(c.at(0, 5).style.bg == Color{});
}

/* The committed row the terminal keeps in scrollback carries the band at
 * colour depths that can show it, and none at 16 colours. */
static void test_user_message_band_reaches_terminal(void) {
    for (const ColorDepth d : {ColorDepth::TrueColor, ColorDepth::Ansi256, ColorDepth::Ansi16}) {
        test::Replay r(Text({}, ""), {20, 8}, theme_default(), {d, true});
        Store<AppState> store(r.root().scheduler(), with_status());
        store.dispatch([](AppState& s) { reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0); });
        r.render(create(App, AppProps{.store = &store}));
        TEST_ASSERT_EQUAL_STRING_MESSAGE("> q", lines(r.screen())[0].c_str(), r.screen().c_str());
        const Color want = d == ColorDepth::Ansi16 ? Color{} : degrade(user_bg(), d);
        for (int x = 0; x < 20; x++) {
            const std::string at = std::to_string(static_cast<int>(d)) + ":" + std::to_string(x);
            TEST_ASSERT_TRUE_MESSAGE(r.vt().style_at(x, 0).bg == want, at.c_str());
        }
        TEST_ASSERT_TRUE(r.vt().style_at(0, 1).bg == Color{});
    }
}

static void test_thinking_is_dim(void) {
    test::Replay r(Text({}, ""), {60, 12});
    Store<AppState> store(r.root().scheduler(), with_status());
    store.dispatch([](AppState& s) {
        reduce(s, ev::TurnStart{TurnKind::User, "q"}, 0);
        reduce(s, ev::ThinkingDelta{"done thought\n\nlive thought"}, 0);
    });
    r.render(create(App, AppProps{.store = &store}));
    std::vector<std::string> l = lines(r.screen());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("done thought", l[2].c_str(), r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("live thought", l[4].c_str());
    TEST_ASSERT_TRUE(r.vt().style_at(0, 2).dim);
    TEST_ASSERT_TRUE(r.vt().style_at(0, 4).dim);
    store.dispatch([](AppState& s) { reduce(s, ev::TextDelta{"answer"}, 0); });
    r.advance(0);
    l = lines(r.screen());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("answer", l[6].c_str(), r.screen().c_str());
    TEST_ASSERT_TRUE(r.vt().style_at(0, 4).dim);
    TEST_ASSERT_FALSE(r.vt().style_at(0, 6).dim);
}

/* --- Fullscreen: the transcript scrolls inside the app above the prompt. --- */

static AppState with_lines(int n) {
    AppState s = with_status();
    std::string text;
    for (int i = 0; i < n; i++) text += "line " + std::to_string(i) + "\n";
    reduce(s, ev::Print{false, text}, 0);
    return s;
}

/* A fullscreen App over a 40x10 screen. */
struct Fullscreen {
    test::Replay r{Text({}, ""), {40, 10}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen};
    Store<AppState> store;
    explicit Fullscreen(AppState s) : store(r.root().scheduler(), std::move(s)) {
        register_text_input_bindings(r.root().keymap());
        register_transcript_bindings(r.root().keymap());
        r.render(create(App, AppProps{.store = &store, .fullscreen = true}));
    }
    std::string row(int y) { return r.vt().row(y); }
    bool pill() { return r.screen().find("Jump to latest message") != std::string::npos; }
};

static void test_fullscreen_pins_prompt_and_follows_bottom(void) {
    Fullscreen f(with_lines(30));
    TEST_ASSERT_TRUE(f.r.vt().alt_screen());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(f.row(9).c_str(), "gpt-x"), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING(">", f.row(8).c_str());
    TEST_ASSERT_EQUAL_STRING("line 29", f.row(6).c_str());
    TEST_ASSERT_EQUAL_STRING("line 23", f.row(0).c_str());
    TEST_ASSERT_FALSE(f.pill());
    f.store.dispatch([](AppState& s) { reduce(s, ev::Print{false, "line 30\n"}, 0); });
    f.r.advance(0);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 30", f.row(6).c_str(), f.r.screen().c_str());
}

static void test_fullscreen_short_transcript_sits_at_top(void) {
    Fullscreen f(with_lines(2));
    TEST_ASSERT_EQUAL_STRING("line 0", f.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING(">", f.row(8).c_str());
}

static void test_fullscreen_page_up_holds_position_and_shows_pill(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("\x1b[5~");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 16", f.row(0).c_str(), f.r.screen().c_str());
    const std::string pill = f.row(6);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(pill.c_str(), "↓ Jump to latest message · Ctrl+End"), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING(" ", pill.substr(0, 1).c_str());
    TEST_ASSERT_TRUE(f.r.vt().style_at(20, 6).inverse);
    TEST_ASSERT_EQUAL_STRING(">", f.row(8).c_str());
    f.store.dispatch([](AppState& s) { reduce(s, ev::Print{false, "new output\n"}, 0); });
    f.r.advance(0);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 16", f.row(0).c_str(), f.r.screen().c_str());
    TEST_ASSERT_TRUE(f.pill());
    f.r.keys("\x1b[1;5F");
    TEST_ASSERT_FALSE_MESSAGE(f.pill(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("new output", f.row(6).c_str());
}

static void test_fullscreen_page_down_returns_to_bottom(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("\x1b[5~");
    f.r.keys("\x1b[5~");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 10", f.row(0).c_str(), f.r.screen().c_str());
    f.r.keys("\x1b[6~");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 16", f.row(0).c_str(), f.r.screen().c_str());
    f.r.keys("\x1b[6~\x1b[6~");
    TEST_ASSERT_FALSE_MESSAGE(f.pill(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("line 29", f.row(6).c_str());
}

static void test_fullscreen_wheel_scrolls_and_click_on_pill_jumps(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("\x1b[<64;5;3M");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 20", f.row(0).c_str(), f.r.screen().c_str());
    f.r.keys("\x1b[<64;5;3M");
    TEST_ASSERT_EQUAL_STRING("line 17", f.row(0).c_str());
    f.r.keys("\x1b[<65;5;3M");
    TEST_ASSERT_EQUAL_STRING("line 20", f.row(0).c_str());
    f.r.keys("\x1b[<0;20;7M\x1b[<0;20;7m");
    TEST_ASSERT_FALSE_MESSAGE(f.pill(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("line 29", f.row(6).c_str());
}

static void test_fullscreen_drag_selects_and_copies(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("\x1b[<0;1;1M\x1b[<32;6;2M");
    TEST_ASSERT_TRUE(f.r.vt().style_at(0, 0).inverse);
    TEST_ASSERT_TRUE(f.r.vt().style_at(5, 1).inverse);
    TEST_ASSERT_FALSE(f.r.vt().style_at(6, 1).inverse);
    TEST_ASSERT_EQUAL_STRING("", f.r.vt().clipboard().c_str());
    f.r.keys("\x1b[<0;6;2m");
    TEST_ASSERT_EQUAL_STRING("bGluZSAyMwpsaW5lIDI=", f.r.vt().clipboard().c_str());  // "line 23\nline 2"
    TEST_ASSERT_TRUE(f.r.vt().style_at(0, 0).inverse);
    f.r.keys("a");
    TEST_ASSERT_FALSE(f.r.vt().style_at(0, 0).inverse);
    TEST_ASSERT_EQUAL_STRING("> a", f.row(8).c_str());
}

static void test_fullscreen_click_without_drag_copies_nothing(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("\x1b[<0;1;1M\x1b[<0;1;1m");
    TEST_ASSERT_EQUAL_STRING("", f.r.vt().clipboard().c_str());
    TEST_ASSERT_FALSE(f.r.vt().style_at(0, 0).inverse);
}

static void test_fullscreen_scrolling_keeps_prompt_text(void) {
    Fullscreen f(with_lines(30));
    f.r.keys("abc\x1b[5~\x1b[<64;5;3Md");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("> abcd", f.row(8).c_str(), f.r.screen().c_str());
}

/* Resizing rewraps the transcript to the new width. */
static void test_fullscreen_resize_rewraps(void) {
    AppState s = with_status();
    reduce(s, ev::Print{false, std::string(30, 'x') + "\n"}, 0);
    Fullscreen f(s);
    TEST_ASSERT_EQUAL_STRING(std::string(30, 'x').c_str(), f.row(0).c_str());
    f.r.resize({20, 10});
    TEST_ASSERT_EQUAL_STRING_MESSAGE(std::string(20, 'x').c_str(), f.row(0).c_str(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING(std::string(10, 'x').c_str(), f.row(1).c_str());
}

/* Every frame lays out the whole transcript, so it must stay cheap. */
static void test_fullscreen_long_transcript_streams_fast(void) {
    Fullscreen f(with_lines(5000));
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; i++) {
        f.store.dispatch([](AppState& s) { reduce(s, ev::TextDelta{"word "}, 0); });
        f.r.advance(0);
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(f.r.screen().c_str(), "word word"), f.r.screen().c_str());
    TEST_ASSERT_LESS_THAN(1000, ms);
}

/* Committed rows live in chunks; a transcript longer than one chunk lays out
 * and scrolls continuously. */
static void test_fullscreen_chunked_transcript_scrolls(void) {
    Fullscreen f(with_lines(70));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 63", f.row(0).c_str(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("line 69", f.row(6).c_str());
    f.r.keys("\x1b[5~");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 56", f.row(0).c_str(), f.r.screen().c_str());
    TEST_ASSERT_TRUE(f.pill());
    f.r.keys("\x1b[1;5F");
    TEST_ASSERT_EQUAL_STRING("line 69", f.row(6).c_str());
}

/* Units are cached per item and only the last item is rescanned, so lines
 * appended to the transcript after the first render still appear. */
static void test_fullscreen_append_across_chunk_boundary(void) {
    Fullscreen f(with_lines(63));
    TEST_ASSERT_EQUAL_STRING("line 62", f.row(6).c_str());
    f.store.dispatch([](AppState& s) { reduce(s, ev::Print{false, "line 63\nline 64\nline 65\n"}, 0); });
    f.r.advance(0);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("line 65", f.row(6).c_str(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("line 59", f.row(0).c_str());
}

/* A block committed after the first render joins the transcript, and the
 * streaming tail below it still renders. */
static void test_fullscreen_committed_block_after_render(void) {
    Fullscreen f(with_lines(2));
    f.store.dispatch([](AppState& s) { reduce(s, ev::TextDelta{"hello world\n\nmore"}, 0); });
    f.r.advance(0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(f.r.screen().c_str(), "hello world"), f.r.screen().c_str());
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(f.r.screen().c_str(), "more"), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("line 0", f.row(0).c_str());
}

/* A transcript that shrinks rebuilds the unit cache instead of repeating
 * rows. */
static void test_fullscreen_transcript_shrinking(void) {
    Fullscreen f(with_lines(3));
    TEST_ASSERT_EQUAL_STRING("line 2", f.row(2).c_str());
    f.store.dispatch([](AppState& s) {
        s.transcript.clear();
        s.transcript.push_back({.kind = ItemKind::Notice, .text = "only line"});
        s.revision++;
    });
    f.r.advance(0);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("only line", f.row(0).c_str(), f.r.screen().c_str());
    TEST_ASSERT_EQUAL_STRING("", f.row(1).c_str());
}

/* --- Media blocks in the fullscreen transcript --- */

struct MediaCapture {
    std::vector<std::string> notes;
    static void note(void* ctx, const char* plugin, const char* line) {
        (void)plugin;
        static_cast<MediaCapture*>(ctx)->notes.push_back(line);
    }
    int count(const char* method) const {
        int n = 0;
        const std::string needle = std::string("\"method\":\"") + method + "\"";
        for (const std::string& l : notes) n += l.find(needle) != std::string::npos;
        return n;
    }
    const std::string* find(const char* method) const {
        const std::string needle = std::string("\"method\":\"") + method + "\"";
        for (const std::string& l : notes) {
            if (l.find(needle) != std::string::npos) return &l;
        }
        return nullptr;
    }
};

static MediaHostConfig view_host_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

static ImageBuffer view_png(int w, int h) {
    ImageBuffer b;
    b.base64 = "AAAA";
    b.width = w;
    b.height = h;
    return b;
}

/* A turn that shows a view: the model opens it and its reply embeds it, which
 * is what puts a block in the transcript. */
static void show_view(AppState& s, const char* view = "v1", const char* title = "Chart", int cols = 20,
                      int rows = 6) {
    reduce(s, ev::TurnStart{TurnKind::User, "show"}, 0);
    reduce(s, ev::MediaOpen{"plug", view, title, "", cols, rows}, 0);
    reduce(s, ev::TextDelta{std::string("![") + title + "](media:" + view + ")\n"}, 0);
    reduce(s, ev::RoundEnd{1, 1}, 0);
    reduce(s, ev::TurnEnd{}, 0);
}

/* Root frame order: paint fills the geometry, pump resolves the gated probe
 * and sends media/ready once, the overlay places the frame inside the sync
 * block, and the ack follows the terminal write. */
static void test_fullscreen_media_block_places_frame_and_acks(void) {
    MediaCapture cap;
    FrameHost host(view_host_config(), MediaTransport{.notify = MediaCapture::note, .ctx = &cap});
    test::Replay r(Text({}, ""), {40, 10}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen);
    r.root().set_media_host(&host);
    AppState initial;
    initial.media_host = &host;
    Store<AppState> store(r.root().scheduler(), std::move(initial));
    register_text_input_bindings(r.root().keymap());
    register_transcript_bindings(r.root().keymap());
    r.root().set_media_focus_sink([&store](std::string_view view, bool focused) {
        auto e = std::make_shared<ev::MediaFocus>(ev::MediaFocus{std::string(view), focused});
        store.dispatch([e](AppState& s) { reduce(s, *e, 0); });
    });
    r.render(create(App, AppProps{.store = &store, .fullscreen = true}));
    TEST_ASSERT_EQUAL(0, cap.count("media/ready"));
    TEST_ASSERT_NULL_MESSAGE(strstr(r.screen().c_str(), "a=q"), "no probe without a media block");

    store.dispatch([](AppState& s) { show_view(s); });
    r.advance(0);
    TEST_ASSERT_TRUE_MESSAGE(strstr(r.screen().c_str(), "Chart") != nullptr, r.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(strstr(r.screen().c_str(), "[media: Chart]") != nullptr, r.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(strstr(r.screen().c_str(), "loading") != nullptr, r.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(strstr(r.screen().c_str(), "\u250c") != nullptr, r.screen().c_str());
    /* The probe was sent, and media/ready waits for its reply. */
    TEST_ASSERT_TRUE(r.backend().bytes.find("a=q") != std::string::npos);
    TEST_ASSERT_EQUAL(0, cap.count("media/ready"));

    r.keys("\x1b_Gi=31;OK\x1b\\");
    TEST_ASSERT_TRUE_MESSAGE(host.probe_state() == ProbeState::Kitty, "probe did not resolve");
    TEST_ASSERT_EQUAL_MESSAGE(1, cap.count("media/ready"), cap.notes.empty() ? "no notes" : cap.notes[0].c_str());
    const std::string* ready = cap.find("media/ready");
    TEST_ASSERT_NOT_NULL(ready);
    TEST_ASSERT_TRUE(ready->find("\"graphics\":\"kitty\"") != std::string::npos);
    TEST_ASSERT_TRUE(ready->find("\"shm\":false,\"raw\":false,\"png\":true") != std::string::npos);
    TEST_ASSERT_EQUAL(1, cap.count("media/theme"));

    store.dispatch([&](AppState& s) {
        reduce(s, ev::MediaFrame{"v1", 1, view_png(100, 60), 20, 6}, 0);
    });
    r.advance(0);
    const std::string& bytes = r.backend().bytes;
    const size_t sync = bytes.rfind("\x1b[?2026h");
    const size_t transmit = bytes.find("a=t,f=100", sync);
    const size_t place = bytes.find("a=p,q=2,i=1000,p=1,c=20,r=6", sync);
    TEST_ASSERT_TRUE_MESSAGE(transmit != std::string::npos, bytes.c_str());
    TEST_ASSERT_TRUE_MESSAGE(place != std::string::npos && place > transmit, bytes.c_str());
    TEST_ASSERT_TRUE_MESSAGE(bytes.find("\x1b[?2026l", place) != std::string::npos, "placement inside the sync block");
    TEST_ASSERT_EQUAL(1, cap.count("media/ack"));
    TEST_ASSERT_TRUE(cap.find("media/ack")->find("\"frame\":1,\"shown\":true,\"credit\":true") != std::string::npos);
    /* The pixels are a placement, not text. */
    TEST_ASSERT_NULL(strstr(r.screen().c_str(), "a=p"));
    TEST_ASSERT_NULL(strstr(r.screen().c_str(), "[media:"));
}

/* A press on a block focuses it (no text selection starts); Esc unfocuses. */
static void test_fullscreen_media_click_focuses_and_esc_unfocuses(void) {
    MediaCapture cap;
    FrameHost host(view_host_config(), MediaTransport{.notify = MediaCapture::note, .ctx = &cap});
    test::Replay r(Text({}, ""), {40, 10}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen);
    r.root().set_media_host(&host);
    AppState initial;
    initial.media_host = &host;
    Store<AppState> store(r.root().scheduler(), std::move(initial));
    register_text_input_bindings(r.root().keymap());
    register_transcript_bindings(r.root().keymap());
    r.render(create(App, AppProps{.store = &store, .fullscreen = true}));
    store.dispatch([](AppState& s) { show_view(s); });
    r.advance(0);
    r.keys("\x1b_Gi=31;OK\x1b\\");
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
    r.root().set_media_focus_sink([&store](std::string_view view, bool focused) {
        auto e = std::make_shared<ev::MediaFocus>(ev::MediaFocus{std::string(view), focused});
        store.dispatch([e](AppState& s) { reduce(s, *e, 0); });
    });
    /* Row 0 is the user message; the block's top border is row 1. */
    TEST_ASSERT_TRUE_MESSAGE(r.vt().style_at(0, 1).dim, r.screen().c_str());

    r.keys("\x1b[<0;3;3M\x1b[<0;3;3m");
    TEST_ASSERT_TRUE(host.find_view("v1")->focused);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", r.vt().clipboard().c_str(), "the click started a text selection");
    TEST_ASSERT_FALSE_MESSAGE(r.vt().style_at(0, 1).dim, r.screen().c_str());
    TEST_ASSERT_TRUE(r.vt().style_at(0, 1).fg == Color::ansi(6));

    r.keys("\x1b");
    r.advance(600);
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
    TEST_ASSERT_TRUE_MESSAGE(r.vt().style_at(0, 1).dim, r.screen().c_str());
}

/* Escape reaches the tree before the media focus is dropped: an open choice
 * list dismisses itself, and a second Esc unfocuses the view. */
static void test_fullscreen_media_esc_dismisses_choice_before_unfocus(void) {
    MediaCapture cap;
    FrameHost host(view_host_config(), MediaTransport{.notify = MediaCapture::note, .ctx = &cap});
    test::Replay r(Text({}, ""), {40, 16}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen);
    r.root().set_media_host(&host);
    AppState initial = with_choice();
    initial.media_host = &host;
    Store<AppState> store(r.root().scheduler(), std::move(initial));
    register_text_input_bindings(r.root().keymap());
    register_select_bindings(r.root().keymap());
    register_transcript_bindings(r.root().keymap());
    int cancelled = 0;
    r.root().set_media_focus_sink([&store](std::string_view view, bool focused) {
        auto e = std::make_shared<ev::MediaFocus>(ev::MediaFocus{std::string(view), focused});
        store.dispatch([e](AppState& s) { reduce(s, *e, 0); });
    });
    r.render(create(App, AppProps{.store = &store,
                                  .on_choose_cancel = [&] { cancelled++; },
                                  .fullscreen = true}));
    store.dispatch([](AppState& s) { show_view(s); });
    r.advance(0);
    r.keys("\x1b_Gi=31;OK\x1b\\");
    r.keys("\x1b[<0;3;3M\x1b[<0;3;3m");
    TEST_ASSERT_TRUE_MESSAGE(host.find_view("v1")->focused, r.screen().c_str());

    r.keys("\x1b");
    r.advance(600);
    TEST_ASSERT_EQUAL_MESSAGE(1, cancelled, "Esc did not dismiss the choice list");
    TEST_ASSERT_TRUE_MESSAGE(host.find_view("v1")->focused, "Esc unfocused the view as well as dismissing the list");

    store.dispatch([](AppState& s) { reduce(s, ev::CloseChoice{}, 0); });
    r.advance(0);
    r.keys("\x1b");
    r.advance(600);
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
}

/* Without a frame host (the plain sink's state) the block is its text
 * fallback; the block still takes its rows in the transcript. */
static void test_fullscreen_media_block_without_host_shows_fallback(void) {
    AppState s = with_status();
    show_view(s, "v1", "Chart", 44, 6);
    test::Replay r(Text({}, ""), {60, 10}, theme_default(), {ColorDepth::Ansi16, true}, Mode::Fullscreen);
    Store<AppState> store(r.root().scheduler(), std::move(s));
    register_text_input_bindings(r.root().keymap());
    register_transcript_bindings(r.root().keymap());
    r.render(create(App, AppProps{.store = &store, .fullscreen = true}));
    const std::string screen = r.screen();
    TEST_ASSERT_TRUE_MESSAGE(screen.find("Chart") != std::string::npos, screen.c_str());
    TEST_ASSERT_TRUE_MESSAGE(screen.find("[media: Chart]") != std::string::npos, screen.c_str());
    TEST_ASSERT_TRUE_MESSAGE(screen.find("graphics not supported in this terminal") != std::string::npos, screen.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_prompt_lists_completions_above_status);
    RUN_TEST(test_completions_fit_short_terminal);
    RUN_TEST(test_choice_shows_no_completions);
    RUN_TEST(test_user_message_band_spans_rows);
    RUN_TEST(test_user_message_band_reaches_terminal);
    RUN_TEST(test_thinking_is_dim);
    RUN_TEST(test_choice_replaces_prompt);
    RUN_TEST(test_choice_title_lines_and_hints);
    RUN_TEST(test_choice_picks_and_cancels);
    RUN_TEST(test_table_item_snapshot);
    RUN_TEST(test_footer_text);
    RUN_TEST(test_idle_prompt_and_footer);
    RUN_TEST(test_agents_row_while_busy);
    RUN_TEST(test_non_interactive_renders_no_prompt);
    RUN_TEST(test_streaming_tail);
    RUN_TEST(test_busy_footer_gap_below_any_row);
    RUN_TEST(test_tool_row);
    RUN_TEST(test_tool_row_long_args_keep_name_and_timer);
    RUN_TEST(test_live_rows_gap_below_transcript);
    RUN_TEST(test_idle_footer_hangs_off_answer);
    RUN_TEST(test_prompt_gap_below_output);
    RUN_TEST(test_queued_above_prompt);
    RUN_TEST(test_steering_above_queued);
    RUN_TEST(test_pending_below_activity_row);
    RUN_TEST(test_narrow_status_keeps_model);
    RUN_TEST(test_spacing_matrix);
    RUN_TEST(test_long_text_item_renders_linearly);
    RUN_TEST(test_prompt_keeps_input_when_rows_change);
    RUN_TEST(test_fullscreen_pins_prompt_and_follows_bottom);
    RUN_TEST(test_fullscreen_short_transcript_sits_at_top);
    RUN_TEST(test_fullscreen_page_up_holds_position_and_shows_pill);
    RUN_TEST(test_fullscreen_page_down_returns_to_bottom);
    RUN_TEST(test_fullscreen_wheel_scrolls_and_click_on_pill_jumps);
    RUN_TEST(test_fullscreen_drag_selects_and_copies);
    RUN_TEST(test_fullscreen_click_without_drag_copies_nothing);
    RUN_TEST(test_fullscreen_scrolling_keeps_prompt_text);
    RUN_TEST(test_fullscreen_resize_rewraps);
    RUN_TEST(test_fullscreen_long_transcript_streams_fast);
    RUN_TEST(test_fullscreen_chunked_transcript_scrolls);
    RUN_TEST(test_fullscreen_append_across_chunk_boundary);
    RUN_TEST(test_fullscreen_committed_block_after_render);
    RUN_TEST(test_fullscreen_transcript_shrinking);
    RUN_TEST(test_fullscreen_media_block_places_frame_and_acks);
    RUN_TEST(test_fullscreen_media_click_focuses_and_esc_unfocuses);
    RUN_TEST(test_fullscreen_media_esc_dismisses_choice_before_unfocus);
    RUN_TEST(test_fullscreen_media_block_without_host_shows_fallback);
    return UNITY_END();
}
