#include "unity.h"
#include "ui/tui/style/style.hpp"

#include <string>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::Color;
using tui::ColorDepth;
using tui::Style;
using tui::TermStyleCaps;

static void assert_color(Color expected, Color actual) {
    TEST_ASSERT_EQUAL_INT(expected.kind, actual.kind);
    TEST_ASSERT_EQUAL_UINT8(expected.index, actual.index);
    TEST_ASSERT_EQUAL_UINT8(expected.r, actual.r);
    TEST_ASSERT_EQUAL_UINT8(expected.g, actual.g);
    TEST_ASSERT_EQUAL_UINT8(expected.b, actual.b);
}

static void test_parse_color(void) {
    assert_color(Color::rgb(95, 215, 255), *tui::parse_color("#5fd7ff"));
    assert_color(Color::ansi(14), *tui::parse_color("bright_cyan"));
    assert_color(Color::ansi(8), *tui::parse_color("gray"));
    TEST_ASSERT_FALSE(tui::parse_color("nope").has_value());
}

static void test_degrade(void) {
    assert_color(Color::idx(81), tui::degrade(Color::rgb(95, 215, 255), ColorDepth::Ansi256));
    assert_color(Color::idx(244), tui::degrade(Color::rgb(128, 128, 128), ColorDepth::Ansi256));
    assert_color(Color::ansi(9), tui::degrade(Color::idx(196), ColorDepth::Ansi16));
    assert_color(Color{}, tui::degrade(Color::ansi(1), ColorDepth::None));
}

static void test_detect_caps(void) {
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::None, true} ==
                      tui::detect_style_caps({true, "1", "xterm-256color", nullptr, ""})));
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::None, false} ==
                      tui::detect_style_caps({false, nullptr, "xterm-256color", nullptr, ""})));
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::TrueColor, true} ==
                      tui::detect_style_caps({true, nullptr, "xterm", "truecolor", ""})));
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::Ansi256, true} ==
                      tui::detect_style_caps({true, nullptr, "xterm-256color", nullptr, ""})));
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::None, false} ==
                      tui::detect_style_caps({true, nullptr, "xterm", nullptr, "never"})));
    TEST_ASSERT_TRUE((TermStyleCaps{ColorDepth::None, false} ==
                      tui::detect_style_caps({true, nullptr, "dumb", nullptr, ""})));
}

static std::string sgr(const Style& from, const Style& to, TermStyleCaps caps) {
    std::string out;
    tui::append_sgr(out, from, to, caps);
    return out;
}

static void test_append_sgr(void) {
    const TermStyleCaps c16{ColorDepth::Ansi16, true};
    const Style red_bold{.fg = Color::ansi(1), .bold = true};
    const Style red{.fg = Color::ansi(1)};
    TEST_ASSERT_EQUAL_STRING("\x1b[1;31m", sgr({}, red_bold, c16).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[0;31m", sgr(red_bold, red, c16).c_str());
    TEST_ASSERT_EQUAL_STRING("", sgr(red, red, c16).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[1m", sgr({}, red_bold, {ColorDepth::None, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("", sgr({}, red_bold, {ColorDepth::None, false}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[38;5;81m", sgr({}, {.fg = Color::rgb(95, 215, 255)}, {ColorDepth::Ansi256, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[48;2;1;2;3m", sgr({}, {.bg = Color::rgb(1, 2, 3)}, {ColorDepth::TrueColor, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[94m", sgr({}, {.fg = Color::ansi(12)}, c16).c_str());
}

static void test_background_degrades_to_none_at_16(void) {
    const Style grey{.bg = Color::rgb(55, 55, 55)};
    TEST_ASSERT_EQUAL_STRING("\x1b[48;2;55;55;55m", sgr({}, grey, {ColorDepth::TrueColor, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[48;5;237m", sgr({}, grey, {ColorDepth::Ansi256, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("", sgr({}, grey, {ColorDepth::Ansi16, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("", sgr({}, {.bg = Color::idx(237)}, {ColorDepth::Ansi16, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[41m", sgr({}, {.bg = Color::ansi(1)}, {ColorDepth::Ansi16, true}).c_str());
    TEST_ASSERT_EQUAL_STRING("\x1b[31m", sgr({}, {.fg = Color::rgb(205, 0, 0)}, {ColorDepth::Ansi16, true}).c_str());
}

static void test_apply_patch(void) {
    Style s = tui::apply({.fg = Color::ansi(1), .bold = true}, {.fg = Color::ansi(2), .bold = false});
    assert_color(Color::ansi(2), s.fg);
    TEST_ASSERT_FALSE(s.bold);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_parse_color);
    RUN_TEST(test_degrade);
    RUN_TEST(test_detect_caps);
    RUN_TEST(test_append_sgr);
    RUN_TEST(test_background_degrades_to_none_at_16);
    RUN_TEST(test_apply_patch);
    return UNITY_END();
}
