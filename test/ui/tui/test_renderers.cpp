#include "unity.h"
#include "ui/tui/render/fullscreen_renderer.hpp"
#include "ui/tui/render/inline_renderer.hpp"
#include "ui/tui/term/backend.hpp"
#include "vt_screen.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::CellBuffer;
using tui::MemoryBackend;
using tui::Point;
using tui::test::VtScreen;

static const tui::TermStyleCaps kCaps{tui::ColorDepth::Ansi16, true};

static CellBuffer rows(int w, std::vector<std::string> lines) {
    CellBuffer b(w, (int)lines.size());
    for (int y = 0; y < (int)lines.size(); y++) b.put_text(0, y, lines[y], {}, {0, 0, w, b.height()});
    return b;
}

/* Feeds everything the backend received since the last call into the screen. */
static void pump(MemoryBackend& m, VtScreen& s, size_t& seen) {
    s.feed(std::string_view(m.bytes).substr(seen));
    seen = m.bytes.size();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, s.errors().size(), s.errors().empty() ? "" : s.errors()[0].c_str());
}

static size_t without_sync(const std::string& frame) {
    size_t n = frame.size();
    for (const char* marker : {"\x1b[?2026h", "\x1b[?2026l"}) {
        if (frame.find(marker) != std::string::npos) n -= 8;
    }
    return n;
}

static void test_first_frame(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("a", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("b", s.row(1).c_str());
}

static void test_small_change_is_small_write(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), std::nullopt);
    pump(m, s, seen);
    r.frame(nullptr, rows(20, {"a", "bb"}), std::nullopt);
    const std::string second = m.bytes.substr(seen);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("bb", s.row(1).c_str());
    TEST_ASSERT_TRUE_MESSAGE(without_sync(second) < 20, second.c_str());
}

static void test_commit_goes_above_live_region(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    CellBuffer c1 = rows(20, {"c1"});
    r.frame(&c1, rows(20, {"a"}), std::nullopt);
    pump(m, s, seen);
    CellBuffer c2 = rows(20, {"c2"});
    r.frame(&c2, rows(20, {"a"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("c1", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("c2", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("a", s.row(2).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(3).c_str());
}

static void test_shrink_clears_freed_rows(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"x", "y", "z"}), std::nullopt);
    r.frame(nullptr, rows(20, {"x"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("x", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(2).c_str());
    r.frame(nullptr, rows(20, {"x", "w"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("w", s.row(1).c_str());
}

static void test_tall_region_clipped_and_resize(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    const CellBuffer six = rows(20, {"L0", "L1", "L2", "L3", "L4", "L5"});
    r.frame(nullptr, six, std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("L2", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("L5", s.row(3).c_str());

    m.set_size({10, 3});
    s.resize(10, 3);
    r.on_resize({10, 3});
    r.frame(nullptr, rows(10, {"L0", "L1", "L2", "L3", "L4", "L5"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("L4", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("L5", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(2).c_str());
}

static void test_cursor_placement(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"> hi", "footer"}), Point{4, 0});
    pump(m, s, seen);
    TEST_ASSERT_TRUE((s.cursor() == Point{4, 0}));
    TEST_ASSERT_TRUE(s.cursor_visible());
    r.frame(nullptr, rows(20, {"> hiy", "footer"}), Point{5, 0});
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("> hiy", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("footer", s.row(1).c_str());
    TEST_ASSERT_TRUE((s.cursor() == Point{5, 0}));
}

static void test_teardown_leaves_cursor_below(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), Point{0, 0});
    r.teardown();
    pump(m, s, seen);
    TEST_ASSERT_TRUE((s.cursor() == Point{0, 2}));
    TEST_ASSERT_TRUE(s.cursor_visible());
}

static void test_fullscreen(void) {
    MemoryBackend m({10, 3}, kCaps);
    VtScreen s(10, 3);
    size_t seen = 0;
    s.feed("shell");
    tui::FullscreenRenderer f(m);
    f.enter();
    f.frame(rows(10, {"", "  mid", ""}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(s.alt_screen());
    TEST_ASSERT_TRUE(s.mouse());
    TEST_ASSERT_EQUAL_STRING("  mid", s.row(1).c_str());
    f.frame(rows(10, {"top", "  mid", ""}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("top", s.row(0).c_str());
    f.leave();
    pump(m, s, seen);
    TEST_ASSERT_FALSE(s.alt_screen());
    TEST_ASSERT_FALSE(s.mouse());
    TEST_ASSERT_EQUAL_STRING("shell", s.row(0).c_str());
}

static void test_full_rows_keep_last_column(void) {
    MemoryBackend m({5, 5}, kCaps);
    VtScreen s(5, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(5, {"a"}), std::nullopt);
    r.frame(nullptr, rows(5, {"a", "vwxyz"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("vwxyz", s.row(1).c_str());

    MemoryBackend fm({5, 3}, kCaps);
    VtScreen fs(5, 3);
    size_t fseen = 0;
    tui::FullscreenRenderer f(fm);
    f.enter();
    f.frame(rows(5, {"abcde", "12345"}), std::nullopt);
    pump(fm, fs, fseen);
    TEST_ASSERT_EQUAL_STRING("abcde", fs.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("12345", fs.row(1).c_str());
}

static void test_resize_counts_wrap_segments_before_cursor(void) {
    MemoryBackend m({10, 5}, kCaps);
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(10, {"aaaaaaaaaa", "bbbbbbbbbb"}), std::nullopt);
    m.bytes.clear();
    m.set_size({6, 5});
    r.on_resize({6, 5});
    r.frame(nullptr, rows(6, {"aaaaaa"}), std::nullopt);
    TEST_ASSERT_EQUAL_STRING("\x1b[?2026h\x1b[?25l\x1b[3A", m.bytes.substr(0, 18).c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_first_frame);
    RUN_TEST(test_small_change_is_small_write);
    RUN_TEST(test_commit_goes_above_live_region);
    RUN_TEST(test_shrink_clears_freed_rows);
    RUN_TEST(test_tall_region_clipped_and_resize);
    RUN_TEST(test_cursor_placement);
    RUN_TEST(test_teardown_leaves_cursor_below);
    RUN_TEST(test_fullscreen);
    RUN_TEST(test_full_rows_keep_last_column);
    RUN_TEST(test_resize_counts_wrap_segments_before_cursor);
    return UNITY_END();
}
