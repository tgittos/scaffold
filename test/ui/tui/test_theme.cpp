#include "unity.h"
#include "ui/tui/style/theme.hpp"

#include <array>
#include <string_view>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::Color;

static constexpr std::array<std::string_view, 24> kTokens = {
    "user_message_bg", "text", "dim", "accent", "success", "warning", "error", "thinking", "heading", "link",
    "code.text", "code.border", "table.border", "prompt", "selection", "spinner",
    "status.left", "status.right", "status.context.warn", "status.context.critical",
    "syntax.string", "syntax.number", "syntax.comment", "syntax.keyword",
};

static void test_default_error_is_red(void) {
    tui::StylePatch p = tui::theme_default().token("error");
    TEST_ASSERT_TRUE(p.fg.has_value());
    TEST_ASSERT_TRUE(*p.fg == Color::ansi(1));
}

static void test_unknown_token_is_empty(void) {
    TEST_ASSERT_TRUE(tui::theme_default().token("missing") == tui::StylePatch{});
}

static void test_mono_drops_colour_keeps_attributes(void) {
    TEST_ASSERT_FALSE(tui::theme_mono().token("error").fg.has_value());
    TEST_ASSERT_TRUE(tui::theme_mono().token("heading").bold.value_or(false));
}

static void test_extended_overrides_one_token(void) {
    tui::Theme t = tui::theme_default().extended("x", {{"accent", {.fg = Color::rgb(1, 2, 3)}}});
    TEST_ASSERT_EQUAL_STRING("x", t.name.c_str());
    TEST_ASSERT_TRUE(*t.token("accent").fg == Color::rgb(1, 2, 3));
    TEST_ASSERT_TRUE(t.token("error") == tui::theme_default().token("error"));
}

static void test_every_token_defined(void) {
    for (std::string_view name : kTokens) {
        TEST_ASSERT_TRUE_MESSAGE(tui::theme_default().tokens.contains(std::string(name)), name.data());
        TEST_ASSERT_TRUE_MESSAGE(tui::theme_mono().tokens.contains(std::string(name)), name.data());
    }
}

static void test_builtin_scheme_is_dark_with_no_background(void) {
    TEST_ASSERT_EQUAL_STRING("dark", tui::theme_default().scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", tui::theme_default().background.c_str());
    TEST_ASSERT_EQUAL_STRING("dark", tui::theme_mono().scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", tui::theme_mono().background.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_default_error_is_red);
    RUN_TEST(test_unknown_token_is_empty);
    RUN_TEST(test_mono_drops_colour_keeps_attributes);
    RUN_TEST(test_extended_overrides_one_token);
    RUN_TEST(test_every_token_defined);
    RUN_TEST(test_builtin_scheme_is_dark_with_no_background);
    return UNITY_END();
}
