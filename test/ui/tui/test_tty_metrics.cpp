#include "unity.h"
#include "ui/tui/core/root.hpp"
#include "ui/tui/term/backend.hpp"
#include "replay.hpp"
#include "vt_screen.hpp"

#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static void test_memory_backend_metrics_follows_its_size(void) {
    MemoryBackend m({80, 24}, {ColorDepth::Ansi16, true});
    TEST_ASSERT_TRUE((m.metrics() == CellMetrics{80, 24, 0, 0}));

    m.set_metrics({100, 30, 800, 600});
    TEST_ASSERT_TRUE((m.metrics() == CellMetrics{100, 30, 800, 600}));

    /* A size change moves the grid and keeps the reported pixel size. */
    m.set_size({90, 25});
    TEST_ASSERT_TRUE((m.metrics() == CellMetrics{90, 25, 800, 600}));
}

static void test_root_reports_backend_metrics(void) {
    MemoryBackend m({40, 10}, {ColorDepth::Ansi16, true});
    m.set_metrics({40, 10, 320, 170});
    Root root(m, {.clock = [] { return int64_t{0}; }});
    TEST_ASSERT_TRUE((root.metrics() == CellMetrics{40, 10, 320, 170}));

    /* Read on demand, so a later report is seen without a frame. */
    m.set_metrics({50, 12, 400, 204});
    TEST_ASSERT_TRUE((root.metrics() == CellMetrics{50, 12, 400, 204}));
}

static void test_replay_root_metrics_reflect_backend(void) {
    test::Replay r(Text({}, ""), {60, 10});
    TEST_ASSERT_TRUE((r.root().metrics() == CellMetrics{60, 10, 0, 0}));
    r.backend().set_metrics({60, 10, 480, 200});
    TEST_ASSERT_TRUE((r.root().metrics() == CellMetrics{60, 10, 480, 200}));
    r.resize({50, 8});
    TEST_ASSERT_TRUE((r.root().metrics() == CellMetrics{50, 8, 480, 200}));
}

static void test_root_forwards_replies_to_the_sink(void) {
    test::Replay r(Text({}, ""), {40, 4});
    std::vector<InputEvent> got;
    r.root().set_reply_sink([&](const InputEvent& e) { got.push_back(e); });
    r.keys("\x1b_Gi=31;OK\x1b\\\x1b[?62;22cx");
    TEST_ASSERT_EQUAL_UINT(2, got.size());
    TEST_ASSERT_TRUE(std::holds_alternative<ApcEvent>(got[0]));
    TEST_ASSERT_EQUAL_STRING("Gi=31;OK", std::get<ApcEvent>(got[0]).payload.c_str());
    TEST_ASSERT_TRUE(std::holds_alternative<Da1Event>(got[1]));
    TEST_ASSERT_EQUAL_UINT(0, r.vt().errors().size());
}

static void test_root_drops_replies_without_a_sink(void) {
    test::Replay r(Text({}, ""), {40, 4});
    r.keys("\x1b_Gi=31;OK\x1b\\\x1b[?62;22c");
    TEST_ASSERT_EQUAL_UINT(0, r.vt().errors().size());
    TEST_ASSERT_EQUAL_STRING("", r.screen().c_str());
}

/* Only a kitty-graphics ('G'-prefixed) APC is a reply worth reporting. */
static void test_root_forwards_only_graphics_apc(void) {
    test::Replay r(Text({}, ""), {40, 4});
    std::vector<InputEvent> got;
    r.root().set_reply_sink([&](const InputEvent& e) { got.push_back(e); });
    r.keys("\x1b_NotGraphics\x1b\\\x1b_\x1b\\\x1b_Ga=t\x1b\\\x1b[?62;22c");
    TEST_ASSERT_EQUAL_UINT(2, got.size());
    TEST_ASSERT_TRUE(std::holds_alternative<ApcEvent>(got[0]));
    TEST_ASSERT_EQUAL_STRING("Ga=t", std::get<ApcEvent>(got[0]).payload.c_str());
    TEST_ASSERT_TRUE(std::holds_alternative<Da1Event>(got[1]));
    TEST_ASSERT_EQUAL_UINT(0, r.vt().errors().size());
    TEST_ASSERT_EQUAL_STRING("", r.screen().c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_memory_backend_metrics_follows_its_size);
    RUN_TEST(test_root_reports_backend_metrics);
    RUN_TEST(test_replay_root_metrics_reflect_backend);
    RUN_TEST(test_root_forwards_replies_to_the_sink);
    RUN_TEST(test_root_drops_replies_without_a_sink);
    RUN_TEST(test_root_forwards_only_graphics_apc);
    return UNITY_END();
}
