#include "unity.h"
#include "vt_screen.hpp"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::Point;
using tui::test::VtScreen;

static void assert_clean(const VtScreen& s) {
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, s.errors().size(), s.errors().empty() ? "" : s.errors()[0].c_str());
}

static void test_text_and_crlf(void) {
    VtScreen s(10, 3);
    s.feed("ab\r\nc");
    TEST_ASSERT_EQUAL_STRING("ab", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("c", s.row(1).c_str());
    TEST_ASSERT_TRUE((s.cursor() == Point{1, 1}));
    assert_clean(s);
}

static void test_scrolls_into_scrollback(void) {
    VtScreen s(10, 2);
    s.feed("r1\r\nr2\r\nr3");
    TEST_ASSERT_EQUAL_UINT(1, s.scrollback().size());
    TEST_ASSERT_EQUAL_STRING("r1", s.scrollback()[0].c_str());
    TEST_ASSERT_EQUAL_STRING("r2", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("r3", s.row(1).c_str());
}

static void test_absolute_move(void) {
    VtScreen s(10, 3);
    s.feed("\x1b[2;3H");
    TEST_ASSERT_TRUE((s.cursor() == Point{2, 1}));
}

static void test_column_and_erase_line(void) {
    VtScreen s(10, 3);
    s.feed("xy\x1b[1G\x1b[K");
    TEST_ASSERT_EQUAL_STRING("", s.row(0).c_str());
    assert_clean(s);
}

static void test_relative_moves_and_erase_below(void) {
    VtScreen s(10, 3);
    s.feed("a\r\nb\r\nc\x1b[2A\x1b[1G\x1b[J");
    TEST_ASSERT_EQUAL_STRING("", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(2).c_str());
    s.feed("\x1b[2B\x1b[3Cz");
    TEST_ASSERT_EQUAL_STRING("   z", s.row(2).c_str());
    assert_clean(s);
}

static void test_sgr_colours_cells(void) {
    VtScreen s(10, 3);
    s.feed("\x1b[31mR");
    TEST_ASSERT_TRUE(s.style_at(0, 0).fg == tui::Color::ansi(1));
}

static void test_wide_cluster_takes_two_cells(void) {
    VtScreen s(10, 3);
    s.feed("\xE4\xB8\xAD");
    TEST_ASSERT_EQUAL_STRING("\xE4\xB8\xAD", s.row(0).c_str());
    TEST_ASSERT_TRUE((s.cursor() == Point{2, 0}));
}

static void test_pending_wrap(void) {
    VtScreen s(3, 3);
    s.feed("abc");
    TEST_ASSERT_TRUE((s.cursor() == Point{2, 0}));
    s.feed("d");
    TEST_ASSERT_EQUAL_STRING("abc", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("d", s.row(1).c_str());
}

static void test_modes(void) {
    VtScreen s(10, 3);
    s.feed("main\x1b[?1049h\x1b[?25lalt");
    TEST_ASSERT_TRUE(s.alt_screen());
    TEST_ASSERT_FALSE(s.cursor_visible());
    TEST_ASSERT_EQUAL_STRING("    alt", s.row(0).c_str());
    s.feed("\x1b[?1049l\x1b[?25h\x1b[?2026h\x1b[?2026l\x1b[?2004h");
    TEST_ASSERT_FALSE(s.alt_screen());
    TEST_ASSERT_EQUAL_STRING("main", s.row(0).c_str());
    assert_clean(s);
}

static void test_resize_shorter_keeps_cursor_row(void) {
    VtScreen s(10, 3);
    s.feed("a\r\nb\r\nc");
    s.resize(10, 2);
    TEST_ASSERT_EQUAL_STRING("b", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("c", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("a", s.scrollback()[0].c_str());
    TEST_ASSERT_TRUE((s.cursor() == Point{1, 1}));
}

static void test_unsupported_sequence_recorded(void) {
    VtScreen s(10, 3);
    s.feed("\x1b[5n");
    TEST_ASSERT_EQUAL_UINT(1, s.errors().size());
}

/* The kitty graphics probe writes its query and a DA1 request; neither is an
 * error and neither writes to the grid. */
static void test_da1_request_is_not_an_error(void) {
    VtScreen s(10, 3);
    s.feed("\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c");
    TEST_ASSERT_EQUAL_UINT(0, s.errors().size());
    TEST_ASSERT_EQUAL_STRING("", s.row(0).c_str());
    TEST_ASSERT_EQUAL_UINT(1, s.apc_graphics().size());
}

/* APC graphics strings and DCS strings write nothing to the grid and are
 * not errors; a string split across feeds is still consumed whole. */
static void test_apc_and_dcs_strings_are_consumed(void) {
    VtScreen s(10, 3);
    s.feed("a\x1b_Gi=31;OK\x1b\\b\x1bP1+r544e\x1b\\c");
    TEST_ASSERT_EQUAL_STRING("abc", s.row(0).c_str());
    assert_clean(s);
    s.feed("\x1b_Gi=3");
    s.feed("1;OK\x1b\\d\x1b_Ga=t\x07" "e");
    TEST_ASSERT_EQUAL_STRING("abcde", s.row(0).c_str());
    assert_clean(s);
}

static void test_apc_graphics_commands_recorded(void) {
    VtScreen s(10, 3);
    s.feed("ab\x1b[2;4H\x1b_Ga=p,q=2,i=1000,p=1,c=10,r=4\x1b\\");
    TEST_ASSERT_EQUAL_STRING("ab", s.row(0).c_str());
    TEST_ASSERT_EQUAL_UINT(1, s.apc_graphics().size());
    const tui::test::ApcGraphics& place = s.apc_graphics()[0];
    TEST_ASSERT_EQUAL_STRING("p", place.action.c_str());
    TEST_ASSERT_EQUAL_STRING("p", place.param("a").c_str());
    TEST_ASSERT_EQUAL_STRING("1", place.param("p").c_str());
    TEST_ASSERT_EQUAL_STRING("10", place.param("c").c_str());
    TEST_ASSERT_EQUAL_STRING("4", place.param("r").c_str());
    TEST_ASSERT_TRUE(place.has("i"));
    TEST_ASSERT_FALSE(place.has("x"));
    TEST_ASSERT_EQUAL_UINT(0, place.payload_len);
    TEST_ASSERT_TRUE((place.cursor == Point{3, 1}));
    assert_clean(s);

    /* Payload bytes are counted, not written to the grid; a split string and a
     * BEL terminator both work, and non-G APC strings are not recorded. */
    s.feed("\x1b_Ga=t,f=100,t=d,i=1000,q=2,m=0;AAAA\x07" "z");
    s.feed("\x1b_Ga=d");
    s.feed(",q=2,d=A\x1b\\\x1b_ignore\x1b\\");
    TEST_ASSERT_EQUAL_STRING("ab", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("   z", s.row(1).c_str());
    TEST_ASSERT_EQUAL_UINT(3, s.apc_graphics().size());
    TEST_ASSERT_EQUAL_STRING("t", s.apc_graphics()[1].action.c_str());
    TEST_ASSERT_EQUAL_UINT(4, s.apc_graphics()[1].payload_len);
    TEST_ASSERT_EQUAL_STRING("d", s.apc_graphics()[2].action.c_str());
    TEST_ASSERT_EQUAL_STRING("A", s.apc_graphics()[2].param("d").c_str());
    assert_clean(s);
}

/* An ST split across feeds does not leave its ESC in the payload, so
 * payload_len counts body bytes only. */
static void test_apc_payload_len_with_split_st(void) {
    VtScreen s(10, 3);
    s.feed("\x1b_Ga=t,f=100,i=1000,q=2,m=0;AAAA\x1b");
    s.feed("\\");
    TEST_ASSERT_EQUAL_UINT(1, s.apc_graphics().size());
    TEST_ASSERT_EQUAL_STRING("t", s.apc_graphics()[0].action.c_str());
    TEST_ASSERT_EQUAL_UINT(4, s.apc_graphics()[0].payload_len);
    assert_clean(s);

    /* Same split, with the body itself split too. */
    s.feed("\x1b_Ga=t,f=100,i=1000,q=2,m=0;AB");
    s.feed("CD\x1b");
    s.feed("\\");
    TEST_ASSERT_EQUAL_UINT(2, s.apc_graphics().size());
    TEST_ASSERT_EQUAL_UINT(4, s.apc_graphics()[1].payload_len);
    assert_clean(s);
}

/* A chunk that ends inside the introducer or the terminator still leaves the
 * payload out of the grid and records no error. */
static void test_apc_and_dcs_split_at_the_esc(void) {
    VtScreen s(10, 3);
    s.feed("\x1b");
    s.feed("_Gi=31;OK\x1b\\a");
    TEST_ASSERT_EQUAL_STRING("a", s.row(0).c_str());
    assert_clean(s);

    s.feed("\x1b");
    s.feed("P1+r544e\x1b\\b");
    TEST_ASSERT_EQUAL_STRING("ab", s.row(0).c_str());
    assert_clean(s);

    /* The ST split between its two bytes. */
    s.feed("\x1b_Gi=31;OK\x1b");
    s.feed("\\c");
    TEST_ASSERT_EQUAL_STRING("abc", s.row(0).c_str());
    assert_clean(s);

    s.feed("\x1bP1+r544e\x1b");
    s.feed("\\d");
    TEST_ASSERT_EQUAL_STRING("abcd", s.row(0).c_str());
    assert_clean(s);

    /* An APC ended by BEL, split inside the payload. */
    s.feed("\x1b_Ga=t\x07" "e");
    TEST_ASSERT_EQUAL_STRING("abcde", s.row(0).c_str());
    assert_clean(s);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_text_and_crlf);
    RUN_TEST(test_scrolls_into_scrollback);
    RUN_TEST(test_absolute_move);
    RUN_TEST(test_column_and_erase_line);
    RUN_TEST(test_relative_moves_and_erase_below);
    RUN_TEST(test_sgr_colours_cells);
    RUN_TEST(test_wide_cluster_takes_two_cells);
    RUN_TEST(test_pending_wrap);
    RUN_TEST(test_modes);
    RUN_TEST(test_resize_shorter_keeps_cursor_row);
    RUN_TEST(test_unsupported_sequence_recorded);
    RUN_TEST(test_da1_request_is_not_an_error);
    RUN_TEST(test_apc_and_dcs_strings_are_consumed);
    RUN_TEST(test_apc_graphics_commands_recorded);
    RUN_TEST(test_apc_payload_len_with_split_st);
    RUN_TEST(test_apc_and_dcs_split_at_the_esc);
    return UNITY_END();
}
