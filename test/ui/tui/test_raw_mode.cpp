#include "unity.h"
#include "ui/tui/term/raw_mode.hpp"

#include <pty.h>
#include <termios.h>
#include <unistd.h>

using namespace tui;

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void test_enter_clears_canonical_and_echo(void) {
    int master = -1, slave = -1;
    TEST_ASSERT_EQUAL_INT(0, openpty(&master, &slave, nullptr, nullptr, nullptr));
    termios t0{};
    TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &t0));
    TEST_ASSERT_TRUE((t0.c_lflag & ICANON) != 0);
    {
        std::optional<RawMode> raw = RawMode::enter(slave);
        TEST_ASSERT_TRUE(raw.has_value());
        termios t1{};
        TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &t1));
        TEST_ASSERT_TRUE((t1.c_lflag & (ICANON | ECHO)) == 0);
    }
    termios t2{};
    TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &t2));
    TEST_ASSERT_TRUE((t2.c_lflag & ICANON) != 0);
    close(master);
    close(slave);
}

/* A job-control shell re-cooks the tty while the stopped job is in the
 * background; resume() puts the raw settings back. */
static void test_resume_reapplies_raw_termios(void) {
    int master = -1, slave = -1;
    TEST_ASSERT_EQUAL_INT(0, openpty(&master, &slave, nullptr, nullptr, nullptr));
    std::optional<RawMode> raw = RawMode::enter(slave);
    TEST_ASSERT_TRUE(raw.has_value());
    termios cooked{};
    TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &cooked));
    cooked.c_lflag |= ICANON | ECHO;
    TEST_ASSERT_EQUAL_INT(0, tcsetattr(slave, TCSANOW, &cooked));
    termios mid{};
    TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &mid));
    TEST_ASSERT_TRUE((mid.c_lflag & ICANON) != 0);

    raw->resume();

    termios now{};
    TEST_ASSERT_EQUAL_INT(0, tcgetattr(slave, &now));
    TEST_ASSERT_TRUE((now.c_lflag & (ICANON | ECHO)) == 0);
    close(master);
    close(slave);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_enter_clears_canonical_and_echo);
    RUN_TEST(test_resume_reapplies_raw_termios);
    return UNITY_END();
}
