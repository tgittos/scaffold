#include "unity.h"
#include "ui/tui/app/config_bridge.hpp"

#include <cstdarg>
#include <cstdio>
#include <ftw.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "ui/tui/app/ui.h"

static std::string g_warning;

extern "C" void ui_notice(UiLevel level, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (level == UI_WARN) g_warning = buf;
}

static char g_home[] = "/tmp/theme_load_XXXXXX";

static std::string themes_dir() { return std::string(g_home) + "/themes"; }

static void write_theme(const char* name, const char* json) {
    FILE* f = fopen((themes_dir() + "/" + name + ".json").c_str(), "w");
    fputs(json, f);
    fclose(f);
}

void setUp(void) {
    g_warning.clear();
    snprintf(g_home, sizeof(g_home), "/tmp/theme_load_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_home));
    mkdir(themes_dir().c_str(), 0755);
}

static int remove_entry(const char* path, const struct stat*, int, struct FTW*) {
    return remove(path);
}

void tearDown(void) {
    nftw(g_home, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
}

static void test_theme_file_extends_default(void) {
    write_theme("mine", R"({"extends":"default","tokens":{"accent":"#5fd7ff","thinking":{"fg":245,"italic":true}}})");
    const tui::Theme t = tui::app::load_theme("mine", g_home);
    TEST_ASSERT_TRUE(t.token("accent").fg == tui::Color::rgb(95, 215, 255));
    TEST_ASSERT_TRUE(t.token("thinking").fg == tui::Color::idx(245));
    TEST_ASSERT_TRUE(t.token("thinking").italic == true);
    TEST_ASSERT_TRUE(t.token("error") == tui::theme_default().token("error"));
    TEST_ASSERT_EQUAL_STRING("", g_warning.c_str());
}

static void test_builtin_name(void) {
    TEST_ASSERT_EQUAL_STRING("mono", tui::app::load_theme("mono", g_home).name.c_str());
    TEST_ASSERT_EQUAL_STRING("", g_warning.c_str());
}

static void test_missing_file_warns_and_uses_default(void) {
    const tui::Theme t = tui::app::load_theme("nope", g_home);
    TEST_ASSERT_EQUAL_STRING("default", t.name.c_str());
    TEST_ASSERT_EQUAL_STRING("Theme nope: cannot read themes/nope.json; using default", g_warning.c_str());
}

static void test_invalid_color_warns_and_uses_default(void) {
    write_theme("bad", R"({"tokens":{"accent":"chartreuse-ish"}})");
    const tui::Theme t = tui::app::load_theme("bad", g_home);
    TEST_ASSERT_EQUAL_STRING("default", t.name.c_str());
    TEST_ASSERT_EQUAL_STRING("Theme bad: invalid colour for accent; using default", g_warning.c_str());
}

static void test_keybindings_bind_and_unbind(void) {
    tui::Keymap k;
    k.bind("input", "ctrl+u", "input.kill_start");
    k.bind("input", "alt+enter", "input.newline");
    tui::app::apply_keybindings(k, R"({"input":{"ctrl+j":"input.newline","ctrl+u":null}})");
    TEST_ASSERT_TRUE(k.lookup("input", *tui::Keymap::parse_chord("ctrl+j")) == std::optional<std::string>("input.newline"));
    TEST_ASSERT_FALSE(k.lookup("input", *tui::Keymap::parse_chord("ctrl+u")).has_value());
    TEST_ASSERT_EQUAL_STRING("", g_warning.c_str());
}

static void test_unknown_action_warns_and_skips(void) {
    tui::Keymap k;
    k.bind("input", "enter", "input.submit");
    tui::app::apply_keybindings(k, R"({"input":{"ctrl+j":"input.teleport"}})");
    TEST_ASSERT_FALSE(k.lookup("input", *tui::Keymap::parse_chord("ctrl+j")).has_value());
    TEST_ASSERT_EQUAL_STRING("Keybinding input ctrl+j: unknown action input.teleport", g_warning.c_str());
}

static void test_tokens_array_warns_and_uses_default(void) {
    write_theme("arr", R"({"tokens":["#ffffff"]})");
    const tui::Theme t = tui::app::load_theme("arr", g_home);
    TEST_ASSERT_EQUAL_STRING("default", t.name.c_str());
    TEST_ASSERT_EQUAL_STRING("Theme arr: tokens must be an object; using default", g_warning.c_str());
}

static void test_scheme_and_background_keys(void) {
    write_theme("lightish", R"({"scheme":"light","background":"#F0F0F0","tokens":{"accent":"#000000"}})");
    const tui::Theme t = tui::app::load_theme("lightish", g_home);
    TEST_ASSERT_EQUAL_STRING("light", t.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("#F0F0F0", t.background.c_str());
    TEST_ASSERT_EQUAL_STRING("", g_warning.c_str());
}

static void test_scheme_and_background_inherit_and_clear(void) {
    write_theme("base", R"({"scheme":"light","background":"#123456"})");
    write_theme("child", R"({"extends":"base","tokens":{"accent":"#111111"}})");
    write_theme("cleared", R"({"extends":"base","background":null})");
    write_theme("darkened", R"({"extends":"base","scheme":"dark"})");
    const tui::Theme child = tui::app::load_theme("child", g_home);
    TEST_ASSERT_EQUAL_STRING("light", child.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("#123456", child.background.c_str());
    const tui::Theme cleared = tui::app::load_theme("cleared", g_home);
    TEST_ASSERT_EQUAL_STRING("light", cleared.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", cleared.background.c_str());
    const tui::Theme darkened = tui::app::load_theme("darkened", g_home);
    TEST_ASSERT_EQUAL_STRING("dark", darkened.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("#123456", darkened.background.c_str());
    TEST_ASSERT_EQUAL_STRING("", g_warning.c_str());
}

static void test_default_scheme_and_background_are_dark_and_empty(void) {
    const tui::Theme t = tui::app::load_theme("default", g_home);
    TEST_ASSERT_EQUAL_STRING("dark", t.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", t.background.c_str());
    const tui::Theme m = tui::app::load_theme("mono", g_home);
    TEST_ASSERT_EQUAL_STRING("dark", m.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", m.background.c_str());
}

static void test_invalid_scheme_warns_and_uses_default(void) {
    write_theme("badscheme", R"({"scheme":"blue"})");
    const tui::Theme t = tui::app::load_theme("badscheme", g_home);
    TEST_ASSERT_EQUAL_STRING("default", t.name.c_str());
    TEST_ASSERT_EQUAL_STRING("Theme badscheme: scheme must be \"dark\" or \"light\"; using default", g_warning.c_str());
}

static void test_invalid_background_warns_and_uses_default(void) {
    write_theme("badbg", R"({"background":"f0f0f0"})");
    const tui::Theme t = tui::app::load_theme("badbg", g_home);
    TEST_ASSERT_EQUAL_STRING("default", t.name.c_str());
    TEST_ASSERT_EQUAL_STRING("Theme badbg: background must be \"#rrggbb\" or null; using default",
                             g_warning.c_str());
}

static void test_context_not_object_warns_and_skips(void) {
    tui::Keymap k;
    k.bind("input", "enter", "input.submit");
    tui::app::apply_keybindings(k, R"({"input":[null,"input.submit"]})");
    TEST_ASSERT_EQUAL_STRING("Keybindings input: must be an object of chord to action", g_warning.c_str());
    TEST_ASSERT_TRUE(k.lookup("input", *tui::Keymap::parse_chord("enter")) == std::optional<std::string>("input.submit"));
    g_warning.clear();
    tui::app::apply_keybindings(k, R"({"input":"x"})");
    TEST_ASSERT_EQUAL_STRING("Keybindings input: must be an object of chord to action", g_warning.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_theme_file_extends_default);
    RUN_TEST(test_builtin_name);
    RUN_TEST(test_missing_file_warns_and_uses_default);
    RUN_TEST(test_invalid_color_warns_and_uses_default);
    RUN_TEST(test_keybindings_bind_and_unbind);
    RUN_TEST(test_unknown_action_warns_and_skips);
    RUN_TEST(test_tokens_array_warns_and_uses_default);
    RUN_TEST(test_scheme_and_background_keys);
    RUN_TEST(test_scheme_and_background_inherit_and_clear);
    RUN_TEST(test_default_scheme_and_background_are_dark_and_empty);
    RUN_TEST(test_invalid_scheme_warns_and_uses_default);
    RUN_TEST(test_invalid_background_warns_and_uses_default);
    RUN_TEST(test_context_not_object_warns_and_skips);
    return UNITY_END();
}
