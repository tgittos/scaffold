#include "unity.h"
#include "ui/tui/components/history.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <unistd.h>

extern "C" void setUp(void) { tui::History::instance().clear(); }
extern "C" void tearDown(void) {}

using tui::History;

static std::string temp_path(void) {
    char tmpl[] = "/tmp/tui_history_XXXXXX";
    const int fd = mkstemp(tmpl);
    close(fd);
    return tmpl;
}

static void test_multiline_round_trip(void) {
    History& h = History::instance();
    const std::string path = temp_path();
    h.add("line1\nline2\\x");
    TEST_ASSERT_TRUE(h.save(path));
    h.clear();
    TEST_ASSERT_EQUAL(0, h.size());
    TEST_ASSERT_TRUE(h.load(path));
    TEST_ASSERT_EQUAL(1, h.size());
    TEST_ASSERT_EQUAL_STRING("line1\nline2\\x", h.at(0).c_str());
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    TEST_ASSERT_EQUAL_STRING("line1\\nline2\\\\x\n", ss.str().c_str());
    unlink(path.c_str());
}

static void test_plain_line_loads_unchanged(void) {
    History& h = History::instance();
    const std::string path = temp_path();
    { std::ofstream(path) << "plain entry\ndir C:\\path\\to\n"; }
    TEST_ASSERT_TRUE(h.load(path));
    TEST_ASSERT_EQUAL_STRING("plain entry", h.at(0).c_str());
    TEST_ASSERT_EQUAL_STRING("dir C:\\path\\to", h.at(1).c_str());
    unlink(path.c_str());
}

static void test_search_back(void) {
    History& h = History::instance();
    h.add("alpha");
    h.add("beta");
    h.add("alps");
    TEST_ASSERT_EQUAL(2, *h.search_back("al", 2));
    TEST_ASSERT_EQUAL(0, *h.search_back("al", 1));
    TEST_ASSERT_FALSE(h.search_back("zz", 2).has_value());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_multiline_round_trip);
    RUN_TEST(test_plain_line_loads_unchanged);
    RUN_TEST(test_search_back);
    return UNITY_END();
}
