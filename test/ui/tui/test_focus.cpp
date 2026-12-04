#include "unity.h"
#include "replay.hpp"
#include "ui/tui/input/focus.hpp"
#include "ui/tui/input/keymap.hpp"

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::vector<std::string> g_log;

static void test_manager_cycles_and_scopes(void) {
    FocusManager f;
    f.add("a", 0, false);
    f.add("b", 1, false);
    f.add("c", 2, false);
    f.settle();
    TEST_ASSERT_EQUAL_STRING("a", f.current()->c_str());
    f.next();
    f.next();
    TEST_ASSERT_EQUAL_STRING("c", f.current()->c_str());
    f.next();
    TEST_ASSERT_EQUAL_STRING("a", f.current()->c_str());
    f.prev();
    TEST_ASSERT_EQUAL_STRING("c", f.current()->c_str());
    f.focus("b");
    const int scope = f.push_scope();
    f.add("m1", 3, false, scope);
    f.add("m2", 4, false, scope);
    f.settle();
    TEST_ASSERT_EQUAL_STRING("m1", f.current()->c_str());
    f.next();
    f.next();
    TEST_ASSERT_EQUAL_STRING("m1", f.current()->c_str());
    f.remove("m1");
    f.remove("m2");
    f.pop_scope(scope);
    TEST_ASSERT_EQUAL_STRING("b", f.current()->c_str());
}

static void test_removing_focused_moves_to_next(void) {
    FocusManager f;
    f.add("a", 0, false);
    f.add("b", 1, false);
    f.add("c", 2, false);
    f.focus("b");
    f.remove("b");
    TEST_ASSERT_EQUAL_STRING("c", f.current()->c_str());
    f.remove("a");
    f.remove("c");
    TEST_ASSERT_FALSE(f.current().has_value());
}

static void test_auto_focus_preferred(void) {
    FocusManager f;
    f.add("a", 0, false);
    f.add("b", 1, true);
    f.settle();
    TEST_ASSERT_EQUAL_STRING("b", f.current()->c_str());
}

static void test_keymap(void) {
    Keymap k;
    TEST_ASSERT_TRUE(k.bind("input", "ctrl+j", "input.newline"));
    KeyEvent ctrl_j{KeyCode::Char, U'j', {.ctrl = true}, {}};
    TEST_ASSERT_EQUAL_STRING("input.newline", k.lookup("input", ctrl_j)->c_str());
    TEST_ASSERT_FALSE(k.lookup("other", ctrl_j).has_value());
    k.unbind("input", "ctrl+j");
    TEST_ASSERT_FALSE(k.lookup("input", ctrl_j).has_value());
    TEST_ASSERT_TRUE((*Keymap::parse_chord("shift+tab") == KeyEvent{KeyCode::Tab, 0, {.shift = true}, {}}));
    TEST_ASSERT_TRUE((*Keymap::parse_chord("Alt+Enter") == KeyEvent{KeyCode::Enter, 0, {.alt = true}, {}}));
    TEST_ASSERT_TRUE((*Keymap::parse_chord("space") == KeyEvent{KeyCode::Char, U' ', {}, {}}));
    TEST_ASSERT_FALSE(Keymap::parse_chord("bogus+").has_value());
    TEST_ASSERT_FALSE(Keymap::parse_chord("hyper+a").has_value());
    TEST_ASSERT_FALSE(k.bind("input", "nope+x", "a"));
}

struct ItemProps {
    std::string id;
    bool operator==(const ItemProps&) const = default;
};
static Element Item(const ItemProps& p, Hooks& h) {
    const FocusState f = h.use_focus({.id = p.id});
    const std::string id = p.id;
    h.use_input([id](const InputEvent& ev) {
        const KeyEvent* k = std::get_if<KeyEvent>(&ev);
        if (k && k->ch == U'x') {
            g_log.push_back(id + " handled x");
            return true;
        }
        return false;
    });
    return Text({}, std::string(f.focused ? "[x] " : "[ ] ") + p.id);
}

struct ListProps {
    std::vector<std::string> ids;
    bool modal = false;
    bool operator==(const ListProps&) const = default;
};
static Element Blocker(const ListProps&, Hooks& h) {
    h.use_focus_scope(true);
    h.use_input([](const InputEvent& ev) {
        const KeyEvent* k = std::get_if<KeyEvent>(&ev);
        if (k && k->ch == U'x') g_log.push_back("blocker got x");
        return true;
    });
    return Text({}, "blocker");
}

static Element Modal(const ListProps&, Hooks& h) {
    h.use_focus_scope(true);
    return Box({.direction = FlexDirection::Column},
               {create(Item, ItemProps{"m1"}), create(Item, ItemProps{"m2"})});
}
static Element List(const ListProps& p, Hooks& h) {
    h.use_input([](const InputEvent& ev) {
        const KeyEvent* k = std::get_if<KeyEvent>(&ev);
        if (k && (k->ch == U'x' || k->ch == U'y')) g_log.push_back("parent saw key");
        return false;
    });
    std::vector<Element> kids;
    for (const std::string& id : p.ids) kids.push_back(create(Item, ItemProps{id}, id));
    if (p.modal) kids.push_back(create(Modal, ListProps{}, "modal"));
    if (p.ids.size() == 1 && p.ids[0] == "blocked") kids.push_back(create(Blocker, ListProps{}, "blocker"));
    return Box({.direction = FlexDirection::Column}, std::move(kids));
}

static void test_tab_cycles_on_screen(void) {
    test::Replay r(create(List, ListProps{{"a", "b", "c"}}), {20, 6});
    TEST_ASSERT_EQUAL_STRING("[x] a\n[ ] b\n[ ] c", r.screen().c_str());
    r.keys("\t");
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[x] b\n[ ] c", r.screen().c_str());
    r.keys("\t\t");
    TEST_ASSERT_EQUAL_STRING("[x] a\n[ ] b\n[ ] c", r.screen().c_str());
    r.keys("\x1b[Z");
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[ ] b\n[x] c", r.screen().c_str());
}

static void test_modal_traps_and_restores_focus(void) {
    test::Replay r(create(List, ListProps{{"a", "b", "c"}}), {20, 8});
    r.keys("\t");
    r.render(create(List, ListProps{{"a", "b", "c"}, true}));
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[ ] b\n[ ] c\n[x] m1\n[ ] m2", r.screen().c_str());
    r.keys("\t\t");
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[ ] b\n[ ] c\n[x] m1\n[ ] m2", r.screen().c_str());
    r.render(create(List, ListProps{{"a", "b", "c"}}));
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[x] b\n[ ] c", r.screen().c_str());
}

static void test_handler_stops_propagation(void) {
    g_log.clear();
    test::Replay r(create(List, ListProps{{"a"}}), {20, 4});
    r.keys("x");
    TEST_ASSERT_EQUAL_UINT(1, g_log.size());
    TEST_ASSERT_EQUAL_STRING("a handled x", g_log[0].c_str());
    r.keys("y");
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    TEST_ASSERT_EQUAL_STRING("parent saw key", g_log[1].c_str());
}

static void test_scope_without_focusables_traps_input(void) {
    g_log.clear();
    test::Replay r(create(List, ListProps{{"blocked"}}), {20, 4});
    r.keys("x");
    TEST_ASSERT_EQUAL_UINT(1, g_log.size());
    TEST_ASSERT_EQUAL_STRING("blocker got x", g_log[0].c_str());
}

static Element Typer(const ItemProps&, Hooks& h) {
    auto [text, set] = h.use_state(std::string());
    h.use_focus({.id = "typer"});
    h.use_input([value = text, set](const InputEvent& ev) {
        const KeyEvent* k = std::get_if<KeyEvent>(&ev);
        if (!k || k->text.empty()) return false;
        set(value + k->text);
        return true;
    });
    return Text({}, "> " + text);
}

static void test_each_event_sees_previous_state(void) {
    test::Replay r(create(Typer, ItemProps{}), {20, 3});
    r.keys("abc");
    TEST_ASSERT_EQUAL_STRING("> abc", r.screen().c_str());
    r.keys("de\x1b[A");
    TEST_ASSERT_EQUAL_STRING("> abcde", r.screen().c_str());
}

static void test_unmounting_focused_item(void) {
    test::Replay r(create(List, ListProps{{"a", "b", "c"}}), {20, 6});
    r.keys("\t");
    r.render(create(List, ListProps{{"a", "c"}}));
    TEST_ASSERT_EQUAL_STRING("[ ] a\n[x] c", r.screen().c_str());
    r.render(create(List, ListProps{{}}));
    TEST_ASSERT_FALSE(r.root().focus().current().has_value());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_manager_cycles_and_scopes);
    RUN_TEST(test_removing_focused_moves_to_next);
    RUN_TEST(test_auto_focus_preferred);
    RUN_TEST(test_keymap);
    RUN_TEST(test_tab_cycles_on_screen);
    RUN_TEST(test_modal_traps_and_restores_focus);
    RUN_TEST(test_handler_stops_propagation);
    RUN_TEST(test_unmounting_focused_item);
    RUN_TEST(test_scope_without_focusables_traps_input);
    RUN_TEST(test_each_event_sees_previous_state);
    return UNITY_END();
}
