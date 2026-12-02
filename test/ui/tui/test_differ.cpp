#include "unity.h"
#include "ui/tui/render/differ.hpp"
#include "ui/tui/render/writer.hpp"

#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::CellBuffer;
using tui::RowPatch;

static CellBuffer buffer(int w, int h, std::vector<const char*> rows) {
    CellBuffer b(w, h);
    for (int y = 0; y < (int)rows.size(); y++) b.put_text(0, y, rows[y], {}, {0, 0, w, h});
    return b;
}

static void assert_patch(RowPatch expected, RowPatch actual) {
    TEST_ASSERT_EQUAL_INT(expected.row, actual.row);
    TEST_ASSERT_EQUAL_INT(expected.first, actual.first);
    TEST_ASSERT_EQUAL_INT(expected.last, actual.last);
    TEST_ASSERT_EQUAL(expected.clear_tail, actual.clear_tail);
}

static void test_identical_buffers_no_patches(void) {
    TEST_ASSERT_EQUAL_UINT(0, tui::diff_rows(buffer(6, 2, {"abc", "de"}), buffer(6, 2, {"abc", "de"})).size());
}

static void test_single_cell_change(void) {
    auto p = tui::diff_rows(buffer(6, 1, {"abcdef"}), buffer(6, 1, {"abcXef"}));
    TEST_ASSERT_EQUAL_UINT(1, p.size());
    assert_patch({0, 3, 3, false}, p[0]);
}

static void test_change_on_wide_continuation_widens_left(void) {
    auto p = tui::diff_rows(buffer(6, 1, {"a中b"}), buffer(6, 1, {"a文b"}));
    TEST_ASSERT_EQUAL_UINT(1, p.size());
    TEST_ASSERT_EQUAL_INT(1, p[0].first);
    TEST_ASSERT_EQUAL_INT(2, p[0].last);
}

static void test_shrinking_text_clears_tail(void) {
    auto p = tui::diff_rows(buffer(6, 1, {"abc"}), buffer(6, 1, {"a"}));
    TEST_ASSERT_EQUAL_UINT(1, p.size());
    TEST_ASSERT_TRUE(p[0].clear_tail);
}

static void test_width_change_repaints_everything(void) {
    auto p = tui::diff_rows(buffer(6, 2, {"ab", "cd"}), buffer(5, 2, {"ab", "cd"}));
    TEST_ASSERT_EQUAL_UINT(2, p.size());
    assert_patch({0, 0, 4, true}, p[0]);
}

static void test_new_rows_are_full_patches(void) {
    auto p = tui::diff_rows(buffer(4, 1, {"ab"}), buffer(4, 2, {"ab", "cd"}));
    TEST_ASSERT_EQUAL_UINT(1, p.size());
    assert_patch({1, 0, 3, true}, p[0]);
}

static void test_writer(void) {
    tui::Writer w({tui::ColorDepth::Ansi16, true});
    w.up(0);
    w.up(2);
    w.col(0);
    w.to(1, 4);
    w.style({.fg = tui::Color::ansi(1)});
    w.text("x");
    w.style({.fg = tui::Color::ansi(1)});
    w.reset();
    w.clear_eol();
    w.cursor(false);
    w.sync(true);
    TEST_ASSERT_EQUAL_STRING("\x1b[2A\x1b[1G\x1b[2;5H\x1b[31mx\x1b[0m\x1b[K\x1b[?25l\x1b[?2026h", w.out().c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_identical_buffers_no_patches);
    RUN_TEST(test_single_cell_change);
    RUN_TEST(test_change_on_wide_continuation_widens_left);
    RUN_TEST(test_shrinking_text_clears_tail);
    RUN_TEST(test_width_change_repaints_everything);
    RUN_TEST(test_new_rows_are_full_patches);
    RUN_TEST(test_writer);
    return UNITY_END();
}
