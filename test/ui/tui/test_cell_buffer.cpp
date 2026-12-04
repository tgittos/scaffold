#include "unity.h"
#include "ui/tui/render/cell_buffer.hpp"
#include "ui/tui/term/backend.hpp"

#include <cstdlib>
#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <thread>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::CellBuffer;
using tui::Rect;

static void test_put_text_wide(void) {
    CellBuffer b(4, 1);
    TEST_ASSERT_EQUAL_INT(4, b.put_text(0, 0, "a中b", {}, {0, 0, 4, 1}));
    TEST_ASSERT_EQUAL_STRING("a", b.at(0, 0).cluster.c_str());
    TEST_ASSERT_EQUAL_STRING("中", b.at(1, 0).cluster.c_str());
    TEST_ASSERT_TRUE(b.at(2, 0).wide_cont);
    TEST_ASSERT_EQUAL_STRING("b", b.at(3, 0).cluster.c_str());
}

static void test_wide_cluster_at_clip_edge_becomes_space(void) {
    CellBuffer b(4, 1);
    b.put_text(0, 0, "a中b", {}, {0, 0, 2, 1});
    TEST_ASSERT_EQUAL_STRING("a", b.at(0, 0).cluster.c_str());
    TEST_ASSERT_EQUAL_STRING(" ", b.at(1, 0).cluster.c_str());
    TEST_ASSERT_FALSE(b.at(2, 0).wide_cont);
    TEST_ASSERT_EQUAL_STRING("a", b.row_text(0).c_str());
}

static void test_overwriting_half_a_wide_cell_blanks_the_other(void) {
    CellBuffer b(4, 1);
    b.put_text(0, 0, "a中b", {}, {0, 0, 4, 1});
    b.put_text(2, 0, "x", {}, {0, 0, 4, 1});
    TEST_ASSERT_EQUAL_STRING(" ", b.at(1, 0).cluster.c_str());
    TEST_ASSERT_EQUAL_STRING("a xb", b.row_text(0).c_str());
}

static void test_escapes_are_not_cells(void) {
    CellBuffer b(5, 1);
    TEST_ASSERT_EQUAL_INT(2, b.put_text(0, 0, "\x1b[31mok", {}, {0, 0, 5, 1}));
    TEST_ASSERT_EQUAL_STRING("ok", b.row_text(0).c_str());
}

static void test_one_column_buffer_survives_wide_text(void) {
    CellBuffer b(1, 1);
    b.put_text(0, 0, "中", {}, {0, 0, 1, 1});
    TEST_ASSERT_EQUAL_STRING(" ", b.at(0, 0).cluster.c_str());
}

static void test_fill_and_used_width(void) {
    CellBuffer b(6, 2);
    b.put_text(0, 0, "abc", {}, {0, 0, 6, 2});
    TEST_ASSERT_EQUAL_INT(3, b.used_width(0));
    TEST_ASSERT_EQUAL_INT(0, b.used_width(1));
    b.fill({0, 1, 2, 1}, {.bg = tui::Color::ansi(4)});
    TEST_ASSERT_EQUAL_INT(2, b.used_width(1));
}

static void test_put_text_never_writes_outside_clip(void) {
    const tui::Style bold{.bold = true};
    CellBuffer b(3, 2);
    b.put_text(2, 0, "\u4E2D", bold, {3, 0, 2, 1});
    TEST_ASSERT_FALSE(b.at(0, 1).style.bold);
    CellBuffer c(4, 1);
    c.put_text(1, 0, "\u4E2D", bold, {2, 0, 0, 1});
    TEST_ASSERT_FALSE(c.at(2, 0).style.bold);
}

static void test_tty_backend_waits_out_eagain(void) {
    int fds[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(fds));
    fcntl(fds[1], F_SETFL, O_NONBLOCK);
    auto tty = tui::TtyBackend::open(fds[1], {});
    const std::string big(256 * 1024, 'x');
    size_t got = 0;
    std::thread reader([&] {
        usleep(50 * 1000);
        char buf[8192];
        while (got < big.size()) {
            ssize_t n = read(fds[0], buf, sizeof(buf));
            if (n <= 0) break;
            got += (size_t)n;
        }
    });
    tty->write(big);
    reader.join();
    TEST_ASSERT_EQUAL_UINT(big.size(), got);
    tty.reset();
    close(fds[0]);
    close(fds[1]);
}

static void test_memory_backend(void) {
    tui::MemoryBackend m({20, 5}, {tui::ColorDepth::Ansi16, true});
    m.write("ab");
    m.write("c");
    TEST_ASSERT_EQUAL_STRING("abc", m.bytes.c_str());
    m.set_size({7, 3});
    TEST_ASSERT_TRUE((m.size() == tui::Size{7, 3}));
}

static void test_tty_backend_writes_and_falls_back_to_env_size(void) {
    int fds[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(fds));
    setenv("COLUMNS", "33", 1);
    setenv("LINES", "11", 1);
    auto tty = tui::TtyBackend::open(fds[1], {});
    TEST_ASSERT_NOT_NULL(tty.get());
    tty->write("hello");
    char buf[8] = {0};
    TEST_ASSERT_EQUAL_INT(5, (int)read(fds[0], buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("hello", buf);
    TEST_ASSERT_TRUE((tty->size() == tui::Size{33, 11}));
    unsetenv("COLUMNS");
    unsetenv("LINES");
    TEST_ASSERT_TRUE((tty->size() == tui::Size{80, 24}));
    tty.reset();
    close(fds[0]);
    close(fds[1]);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_put_text_wide);
    RUN_TEST(test_wide_cluster_at_clip_edge_becomes_space);
    RUN_TEST(test_overwriting_half_a_wide_cell_blanks_the_other);
    RUN_TEST(test_escapes_are_not_cells);
    RUN_TEST(test_one_column_buffer_survives_wide_text);
    RUN_TEST(test_fill_and_used_width);
    RUN_TEST(test_put_text_never_writes_outside_clip);
    RUN_TEST(test_tty_backend_waits_out_eagain);
    RUN_TEST(test_memory_backend);
    RUN_TEST(test_tty_backend_writes_and_falls_back_to_env_size);
    return UNITY_END();
}
