/* Media input routing: the events.hpp -> media/input translation table in
 * frame_host, the FrameHost's focused-view routing, and Root's dispatch order
 * (a focused view takes keys, pastes and mouse events inside its visible rect;
 * Ctrl+C, global keymap chords and Escape stay with reveal/prompt/tree). */
#include "unity.h"
#include "replay.hpp"
#include "ui/tui/app/view.hpp"
#include "ui/tui/components/media_block.hpp"
#include "ui/tui/components/text_input.hpp"
#include "ui/tui/components/select_list.hpp"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/media/kitty_graphics.hpp"

#include <csignal>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;
using namespace tui::app;

namespace {

struct Capture {
    std::vector<std::pair<std::string, std::string>> notes;

    static void note(void* ctx, const char* plugin, const char* line) {
        static_cast<Capture*>(ctx)->notes.push_back({plugin, line});
    }
    int count(const char* needle) const {
        int n = 0;
        for (const auto& note : notes) n += note.second.find(needle) != std::string::npos;
        return n;
    }
    std::vector<std::string> lines_with(const char* needle) const {
        std::vector<std::string> out;
        for (const auto& note : notes) {
            if (note.second.find(needle) != std::string::npos) out.push_back(note.second);
        }
        return out;
    }
    int index_of(const char* needle, int from = 0) const {
        for (int i = from; i < (int)notes.size(); i++) {
            if (notes[i].second.find(needle) != std::string::npos) return i;
        }
        return -1;
    }
};

MediaHostConfig kitty_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

MediaTransport transport_for(Capture& cap) { return MediaTransport{.notify = Capture::note, .ctx = &cap}; }

const CellMetrics kMetrics{80, 24, 800, 480};  // 10 x 20 px cells

KeyEvent key(KeyCode code, Mods mods = {}) { return KeyEvent{code, 0, mods, {}}; }

KeyEvent chr(char32_t ch, Mods mods = {}, std::string text = {}) {
    return KeyEvent{KeyCode::Char, ch, mods, std::move(text)};
}

MouseEvent mouse(MouseEvent::Kind kind, int col, int row, int button = 0, Mods mods = {}) {
    return MouseEvent{kind, button, {col, row}, mods};
}

}  // namespace

/* --- Translation table --- */

static void test_wheel_translation_table(void) {
    const Rect visible{0, 0, 10, 4};
    /* WheelUp scrolls up (negative dy), WheelDown down (positive); one notch
     * is one cell, dx is 0, coordinates are cell + 0.5. */
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"wheel\","
        "\"x\":5.5,\"y\":2.5,\"dx\":0,\"dy\":-1,\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}",
        media_input_event_line("v1", visible, mouse(MouseEvent::WheelUp, 5, 2)).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"wheel\","
        "\"x\":5.5,\"y\":2.5,\"dx\":0,\"dy\":1,\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}",
        media_input_event_line("v1", visible, mouse(MouseEvent::WheelDown, 5, 2)).c_str());
    /* Modifiers pass through unchanged (the plugin inverts on shift); meta
     * mirrors alt. */
    const std::string shifted =
        media_input_event_line("v1", visible, mouse(MouseEvent::WheelUp, 0, 0, 0, {.shift = true}));
    TEST_ASSERT_TRUE(shifted.find("\"shift\":true,\"alt\":false,\"ctrl\":false,\"meta\":false") != std::string::npos);
    const std::string all =
        media_input_event_line("v1", visible, mouse(MouseEvent::WheelDown, 0, 0, 0, {.shift = true, .alt = true, .ctrl = true}));
    TEST_ASSERT_TRUE(all.find("\"dy\":1,\"shift\":true,\"alt\":true,\"ctrl\":true,\"meta\":true") != std::string::npos);
    /* A horizontal delta rides in dx (cells). */
    const std::string dx = media_wheel_line("v1", 0.5, 0.5, -2, 0, {});
    TEST_ASSERT_TRUE(dx.find("\"dx\":-2,\"dy\":0") != std::string::npos);
}

static void test_key_mapping_table(void) {
    struct Named {
        KeyCode code;
        const char* name;
    };
    const Named names[] = {
        {KeyCode::Enter, "return"},   {KeyCode::Escape, "escape"}, {KeyCode::Tab, "tab"},
        {KeyCode::Backspace, "backspace"}, {KeyCode::Delete, "delete"}, {KeyCode::Insert, "insert"},
        {KeyCode::Up, "up"},          {KeyCode::Down, "down"},     {KeyCode::Left, "left"},
        {KeyCode::Right, "right"},    {KeyCode::PageUp, "pageup"}, {KeyCode::PageDown, "pagedown"},
        {KeyCode::Home, "home"},      {KeyCode::End, "end"},       {KeyCode::F1, "f1"},
        {KeyCode::F2, "f2"},          {KeyCode::F3, "f3"},         {KeyCode::F4, "f4"},
        {KeyCode::F5, "f5"},          {KeyCode::F6, "f6"},         {KeyCode::F7, "f7"},
        {KeyCode::F8, "f8"},          {KeyCode::F9, "f9"},         {KeyCode::F10, "f10"},
        {KeyCode::F11, "f11"},        {KeyCode::F12, "f12"},
    };
    const Rect visible{0, 0, 20, 6};
    for (const Named& n : names) {
        TEST_ASSERT_EQUAL_STRING(n.name, media_key_name(key(n.code)).c_str());
        if (n.code == KeyCode::Escape) continue;  // reserved, never forwarded
        const std::string line = media_input_event_line("v1", visible, key(n.code));
        const std::string tail = std::string("\"kind\":\"key\",\"key\":\"") + n.name +
                                 "\",\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}";
        TEST_ASSERT_TRUE_MESSAGE(line.find(tail) != std::string::npos, line.c_str());
    }
    /* A Char is its single character; space is tg's named "space"; a shifted
     * letter sends the shifted text; Ctrl letters carry ctrl (and no text). */
    TEST_ASSERT_EQUAL_STRING("a", media_key_name(chr(U'a', {}, "a")).c_str());
    TEST_ASSERT_EQUAL_STRING("A", media_key_name(chr(U'a', {.shift = true}, "A")).c_str());
    TEST_ASSERT_EQUAL_STRING("space", media_key_name(chr(U' ', {}, " ")).c_str());
    TEST_ASSERT_EQUAL_STRING("space", media_key_name(chr(U' ', {.ctrl = true})).c_str());
    TEST_ASSERT_EQUAL_STRING("\u00e9", media_key_name(chr(U'\u00e9', {}, "\u00e9")).c_str());
    TEST_ASSERT_EQUAL_STRING("c", media_key_name(chr(U'c', {.ctrl = true})).c_str());
    const std::string a = media_input_event_line("v1", visible, chr(U'a', {}, "a"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"key\",\"key\":\"a\","
        "\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}",
        a.c_str());
    const std::string ctrl_a = media_input_event_line("v1", visible, chr(U'a', {.ctrl = true}));
    TEST_ASSERT_TRUE(ctrl_a.find("\"key\":\"a\",\"shift\":false,\"alt\":false,\"ctrl\":true,\"meta\":false") != std::string::npos);
    const std::string alt_a = media_input_event_line("v1", visible, chr(U'a', {.alt = true}, "a"));
    TEST_ASSERT_TRUE(alt_a.find("\"alt\":true,\"ctrl\":false,\"meta\":true") != std::string::npos);
    /* Paste becomes text. */
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"text\","
        "\"text\":\"hi \\\"there\\\"\"}}",
        media_input_event_line("v1", visible, PasteEvent{"hi \"there\""}).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, PasteEvent{""}).c_str());
}

static void test_reserved_keys_never_forwarded(void) {
    const Rect visible{0, 0, 20, 6};
    /* Escape unfocuses, Ctrl+C/Z/\ raise their signals. */
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, key(KeyCode::Escape)).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, chr(U'c', {.ctrl = true})).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, chr(U'z', {.ctrl = true})).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, chr(U'\\', {.ctrl = true})).c_str());
    /* Ctrl+Shift+C is not the signal chord: it goes to the view. */
    const std::string ctrl_shift_c =
        media_input_event_line("v1", visible, chr(U'c', {.shift = true, .ctrl = true}));
    TEST_ASSERT_TRUE(ctrl_shift_c.find("\"kind\":\"key\",\"key\":\"c\"") != std::string::npos);
    TEST_ASSERT_TRUE(ctrl_shift_c.find("\"ctrl\":true") != std::string::npos);
    /* Alt+C is not either. */
    const std::string alt_c = media_input_event_line("v1", visible, chr(U'c', {.alt = true}, "c"));
    TEST_ASSERT_TRUE(alt_c.find("\"kind\":\"key\",\"key\":\"c\"") != std::string::npos);
}

static void test_pointer_translation_and_coordinates(void) {
    const Rect visible{5, 3, 10, 4};
    const std::string press = media_input_event_line("v1", visible, mouse(MouseEvent::Press, 5, 3));
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"pointer\","
        "\"action\":\"press\",\"x\":0.5,\"y\":0.5,\"button\":\"left\","
        "\"shift\":false,\"alt\":false,\"ctrl\":false,\"meta\":false}}",
        press.c_str());
    /* The far corner cell is width - 0.5, height - 0.5. */
    const std::string corner = media_input_event_line("v1", visible, mouse(MouseEvent::Release, 14, 6));
    TEST_ASSERT_TRUE(corner.find("\"action\":\"release\",\"x\":9.5,\"y\":3.5,\"button\":\"left\"") != std::string::npos);
    TEST_ASSERT_TRUE(media_input_event_line("v1", visible, mouse(MouseEvent::Press, 6, 3, 1)).find("\"button\":\"middle\"") !=
                     std::string::npos);
    TEST_ASSERT_TRUE(media_input_event_line("v1", visible, mouse(MouseEvent::Press, 6, 3, 2)).find("\"button\":\"right\"") !=
                     std::string::npos);
    const std::string move = media_input_event_line("v1", visible, mouse(MouseEvent::Move, 7, 4, 0, {.shift = true}));
    TEST_ASSERT_TRUE(move.find("\"action\":\"move\",\"x\":2.5,\"y\":1.5,\"button\":\"left\",\"shift\":true") !=
                     std::string::npos);
    TEST_ASSERT_TRUE(media_input_event_line("v1", visible, mouse(MouseEvent::Press, 6, 4, 0, {.alt = true, .ctrl = true}))
                         .find("\"shift\":false,\"alt\":true,\"ctrl\":true,\"meta\":true") != std::string::npos);
    /* Outside the visible rect nothing is translated. */
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, mouse(MouseEvent::Press, 4, 3)).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, mouse(MouseEvent::Press, 15, 6)).c_str());
    TEST_ASSERT_EQUAL_STRING("", media_input_event_line("v1", visible, mouse(MouseEvent::WheelUp, 4, 3)).c_str());
}

static void test_clipped_view_coordinates_start_at_visible_top(void) {
    /* A block whose top row is scrolled above the viewport: the visible rect
     * is what the painter clipped, so coordinates count from its first
     * visible cell (the block's visible top row is y 0.5). */
    const Rect visible{2, 0, 4, 3};
    const std::string top = media_input_event_line("v1", visible, mouse(MouseEvent::Press, 2, 0));
    TEST_ASSERT_TRUE(top.find("\"x\":0.5,\"y\":0.5") != std::string::npos);
    const std::string bottom = media_input_event_line("v1", visible, mouse(MouseEvent::Press, 5, 2));
    TEST_ASSERT_TRUE(bottom.find("\"x\":3.5,\"y\":2.5") != std::string::npos);
    const std::string wheel = media_input_event_line("v1", visible, mouse(MouseEvent::WheelDown, 3, 1));
    TEST_ASSERT_TRUE(wheel.find("\"x\":1.5,\"y\":1.5,\"dx\":0,\"dy\":1") != std::string::npos);
}

static void test_focus_and_page_input_lines(void) {
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"focus\",\"focused\":true}}",
        media_focus_line("v1", true).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"focus\",\"focused\":false}}",
        media_focus_line("v1", false).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"navigate\","
        "\"url\":\"https://example.com/\\\"q\\\"\"}}",
        media_navigate_line("v1", "https://example.com/\"q\"").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"history\",\"delta\":-1}}",
        media_history_line("v1", -1).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"reload\"}}",
        media_reload_line("v1").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"stop\"}}",
        media_stop_line("v1").c_str());
    TEST_ASSERT_TRUE(media_zoom_line("v1", 1.5).find("\"kind\":\"zoom\",\"level\":1.5}") != std::string::npos);
    TEST_ASSERT_TRUE(media_zoom_line("v1", 0.1).find("\"level\":0.3}") != std::string::npos);
    TEST_ASSERT_TRUE(media_zoom_line("v1", 9).find("\"level\":5}") != std::string::npos);
}

/* --- FrameHost routing --- */

static void test_route_input_requires_focus_and_visible_rect(void) {
    Capture cap;
    FrameHost host(kitty_config(), transport_for(cap));
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 20, 6));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {0, 0, 20, 6}, {0, 0, 80, 24});
    host.pump(0, geo, theme_default(), kMetrics);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, theme_default(), kMetrics);

    /* Unfocused: nothing is routed. */
    TEST_ASSERT_FALSE(host.route_input(chr(U'a', {}, "a")));
    TEST_ASSERT_FALSE(host.route_input(PasteEvent{"hello"}));
    TEST_ASSERT_EQUAL_INT(0, cap.count("\"method\":\"media/input\""));

    /* A click focuses: media/input focus true, then the activity follows. */
    host.focus_view_by_tag(host.view_tag("v1"));
    TEST_ASSERT_TRUE(cap.index_of("\"kind\":\"focus\",\"focused\":true") >= 0);
    TEST_ASSERT_NOT_NULL(host.focused_view());
    host.pump(0, geo, theme_default(), kMetrics);
    TEST_ASSERT_TRUE(cap.count("\"activity\":\"focused\"") == 1);

    TEST_ASSERT_TRUE(host.route_input(chr(U'a', {}, "a")));
    TEST_ASSERT_TRUE(cap.count("\"kind\":\"key\",\"key\":\"a\"") == 1);
    TEST_ASSERT_TRUE(host.route_input(PasteEvent{"pasted"}));
    TEST_ASSERT_TRUE(cap.count("\"kind\":\"text\",\"text\":\"pasted\"") == 1);
    TEST_ASSERT_TRUE(host.route_input(mouse(MouseEvent::WheelUp, 3, 1)));
    TEST_ASSERT_TRUE(cap.count("\"kind\":\"wheel\",\"x\":3.5,\"y\":1.5,\"dx\":0,\"dy\":-1") == 1);
    TEST_ASSERT_TRUE(host.route_input(mouse(MouseEvent::Press, 2, 2)));
    TEST_ASSERT_TRUE(cap.count("\"kind\":\"pointer\",\"action\":\"press\",\"x\":2.5,\"y\":2.5") == 1);
    /* Outside the visible rect, and reserved keys, stay local. */
    TEST_ASSERT_FALSE(host.route_input(mouse(MouseEvent::WheelUp, 30, 1)));
    TEST_ASSERT_FALSE(host.route_input(mouse(MouseEvent::Press, 30, 1)));
    TEST_ASSERT_FALSE(host.route_input(key(KeyCode::Escape)));
    TEST_ASSERT_FALSE(host.route_input(chr(U'c', {.ctrl = true})));
    TEST_ASSERT_EQUAL_INT(1, cap.count("\"kind\":\"wheel\""));
    TEST_ASSERT_EQUAL_INT(1, cap.count("\"kind\":\"pointer\""));

    /* Unfocusing sends focus:false first, then the activity change. */
    const int before = (int)cap.notes.size();
    TEST_ASSERT_EQUAL_INT(1, (int)host.clear_focus().size());
    host.pump(0, geo, theme_default(), kMetrics);
    const int unfocused = cap.index_of("\"kind\":\"focus\",\"focused\":false", before);
    const int visible = cap.index_of("\"activity\":\"visible\"", before);
    TEST_ASSERT_TRUE(unfocused >= before);
    TEST_ASSERT_TRUE(visible > unfocused);
    TEST_ASSERT_NULL(host.focused_view());
    TEST_ASSERT_FALSE(host.route_input(chr(U'a', {}, "a")));
}

static void test_focus_is_exclusive_and_input_goes_to_focused_plugin(void) {
    Capture cap;
    FrameHost host(kitty_config(), transport_for(cap));
    TEST_ASSERT_TRUE(host.open_view("plug-a", "v1", "One", 20, 6));
    TEST_ASSERT_TRUE(host.open_view("plug-b", "v2", "Two", 20, 6));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {0, 0, 20, 6}, {0, 0, 80, 24});
    geo.add(host.view_tag("v2"), {0, 6, 20, 6}, {0, 0, 80, 24});
    host.pump(0, geo, theme_default(), kMetrics);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, theme_default(), kMetrics);

    host.focus_view_by_tag(host.view_tag("v1"));
    TEST_ASSERT_TRUE(host.route_input(chr(U'x', {}, "x")));
    host.focus_view_by_tag(host.view_tag("v2"));
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
    TEST_ASSERT_TRUE(host.find_view("v2")->focused);
    TEST_ASSERT_TRUE(host.route_input(chr(U'y', {}, "y")));
    /* The key went to plug-b only; plug-a saw just its own focus:true and
       focus:false. */
    int a_keys = 0, b_keys = 0;
    for (const auto& note : cap.notes) {
        if (note.second.find("\"kind\":\"key\"") == std::string::npos) continue;
        if (note.first == "plug-a") a_keys++;
        if (note.first == "plug-b") b_keys++;
    }
    TEST_ASSERT_EQUAL_INT(1, a_keys);  // only "x"
    TEST_ASSERT_EQUAL_INT(1, b_keys);  // only "y"
    TEST_ASSERT_TRUE(cap.count("{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\",\"kind\":\"focus\",\"focused\":false}}") == 1);
    TEST_ASSERT_TRUE(cap.count("{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v2\",\"kind\":\"focus\",\"focused\":true}}") == 1);
    /* A pointer in v2's rect is routed to v2 with coordinates relative to it. */
    TEST_ASSERT_TRUE(host.route_input(mouse(MouseEvent::Press, 4, 8)));
    const std::string* last_input = nullptr;
    for (const auto& note : cap.notes) {
        if (note.second.find("\"kind\":\"pointer\"") != std::string::npos) last_input = &note.second;
    }
    TEST_ASSERT_NOT_NULL(last_input);
    TEST_ASSERT_TRUE(last_input->find("\"view\":\"v2\"") != std::string::npos);
    TEST_ASSERT_TRUE(last_input->find("\"x\":4.5,\"y\":2.5") != std::string::npos);
}

static void test_four_view_cap(void) {
    Capture cap;
    FrameHost host(kitty_config(), transport_for(cap));
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "1", 10, 4));
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "2", 10, 4));
    TEST_ASSERT_TRUE(host.open_view("plug", "v3", "3", 10, 4));
    TEST_ASSERT_TRUE(host.open_view("plug", "v4", "4", 10, 4));
    TEST_ASSERT_FALSE(host.open_view("plug", "v5", "5", 10, 4));
    TEST_ASSERT_EQUAL_INT(4, (int)host.view_count());
    TEST_ASSERT_TRUE(cap.count("\"method\":\"media/close\",\"params\":{\"view\":\"v5\",\"reason\":\"too many views\"}") == 1);
    /* Each live view keeps its slot's image id (1000..1003), placement 1. */
    TEST_ASSERT_EQUAL_INT(1000, host.find_view("v1")->image_id);
    TEST_ASSERT_EQUAL_INT(1003, host.find_view("v4")->image_id);
    TEST_ASSERT_EQUAL_INT(1, host.find_view("v4")->instances[0]->placement_id);
}

static void test_close_all_views_sends_close_and_deletes_images(void) {
    Capture cap;
    FrameHost host(kitty_config(), transport_for(cap));
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "One", 20, 6));
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "Two", 20, 6));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {0, 0, 20, 6}, {0, 0, 80, 24});
    geo.add(host.view_tag("v2"), {0, 6, 20, 6}, {0, 0, 80, 24});
    host.pump(0, geo, theme_default(), kMetrics);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, theme_default(), kMetrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted, (int)host.ingest_png_frame("v1", 1, "AAAA", 200, 120, 20, 6));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted, (int)host.ingest_png_frame("v2", 1, "AAAA", 200, 120, 20, 6));
    Writer w(TermStyleCaps{});
    host.plan(w, geo, theme_default());
    TEST_ASSERT_TRUE(w.out().find("a=t,f=100") != std::string::npos);
    TEST_ASSERT_TRUE(host.find_view("v1")->image_present);

    const std::vector<std::string> closed = host.close_all_views("session cleared");
    TEST_ASSERT_EQUAL_INT(2, (int)closed.size());
    TEST_ASSERT_EQUAL_INT(0, (int)host.view_count());
    TEST_ASSERT_TRUE(cap.count("{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"params\":{\"view\":\"v1\",\"reason\":\"session cleared\"}}") == 1);
    TEST_ASSERT_TRUE(cap.count("{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"params\":{\"view\":\"v2\",\"reason\":\"session cleared\"}}") == 1);
    Writer after(TermStyleCaps{});
    MediaGeometrySet empty;
    host.plan(after, empty, theme_default());
    TEST_ASSERT_TRUE_MESSAGE(after.out().find("a=d,q=2,d=I,i=1000") != std::string::npos, after.out().c_str());
    TEST_ASSERT_TRUE_MESSAGE(after.out().find("a=d,q=2,d=I,i=1001") != std::string::npos, after.out().c_str());
    TEST_ASSERT_TRUE(after.out().find("a=p") == std::string::npos);
}

/* --- Root + App: the dispatch order --- */

namespace {

/* A fullscreen App on a kitty terminal; open() adds one media block (v1,
 * 20x6) and answers the probe. */
struct Scene {
    Capture cap;
    FrameHost host;
    std::unique_ptr<test::Replay> r;
    std::unique_ptr<Store<AppState>> store;

    Scene(Size size = {40, 10}) : host(kitty_config(), transport_for(cap)) {
        r = std::make_unique<test::Replay>(Text({}, ""), size, theme_default(),
                                           TermStyleCaps{ColorDepth::Ansi16, true}, Mode::Fullscreen);
        r->root().set_media_host(&host);
        AppState initial;
        initial.media_host = &host;
        store = std::make_unique<Store<AppState>>(r->root().scheduler(), std::move(initial));
        register_text_input_bindings(r->root().keymap());
        register_select_bindings(r->root().keymap());
        register_transcript_bindings(r->root().keymap());
        r->root().set_media_focus_sink([this](std::string_view view, bool focused) {
            auto e = std::make_shared<ev::MediaFocus>(ev::MediaFocus{std::string(view), focused});
            store->dispatch([e](AppState& s) { reduce(s, *e, 0); });
        });
        r->render(create(App, AppProps{.store = store.get(), .fullscreen = true}));
    }

    /* A turn whose reply embeds the view: the block exists only where the
     * reply puts it. */
    void open() {
        store->dispatch([](AppState& s) {
            reduce(s, ev::TurnStart{TurnKind::User, "show"}, 0);
            reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
            reduce(s, ev::TextDelta{"![Chart](media:v1)\n"}, 0);
            reduce(s, ev::RoundEnd{1, 1}, 0);
            reduce(s, ev::TurnEnd{}, 0);
        });
        r->advance(0);
        r->keys("\x1b_Gi=31;OK\x1b\\");
    }

    Rect visible() const { return host.find_view("v1")->visible_rect; }

    void click(int col, int row) {
        r->keys("\x1b[<0;" + std::to_string(col + 1) + ";" + std::to_string(row + 1) + "M");
    }
    void click_view() {
        const Rect v = visible();
        click(v.x + 1, v.y + 1);
    }
    void wheel(MouseEvent::Kind kind, int col, int row) {
        r->keys(std::string("\x1b[<") + (kind == MouseEvent::WheelUp ? "64" : "65") + ";" +
                std::to_string(col + 1) + ";" + std::to_string(row + 1) + "M");
    }
};

}  // namespace

static void test_root_routes_keys_and_paste_to_focused_view(void) {
    Scene s;
    s.open();
    TEST_ASSERT_FALSE_MESSAGE(s.host.find_view("v1")->focused, "a view starts unfocused");
    s.click_view();
    TEST_ASSERT_TRUE_MESSAGE(s.host.find_view("v1")->focused, s.r->screen().c_str());
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"focus\",\"focused\":true") == 1);
    TEST_ASSERT_TRUE(s.store->state().focused_view == "v1");

    /* Typing goes to the view as key notifications, never to the prompt. */
    s.r->keys("xyz");
    TEST_ASSERT_TRUE_MESSAGE(s.cap.count("\"kind\":\"key\",\"key\":\"x\"") == 1, s.cap.notes.back().second.c_str());
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"key\",\"key\":\"y\"") == 1);
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"key\",\"key\":\"z\"") == 1);
    TEST_ASSERT_NULL_MESSAGE(strstr(s.r->screen().c_str(), "> xyz"), s.r->screen().c_str());
    /* Named keys keep their names; Enter is a key, not a submit. */
    s.r->keys("\x1b[A");
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"key\",\"key\":\"up\"") == 1);
    s.r->keys("\r");
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"key\",\"key\":\"return\"") == 1);
    TEST_ASSERT_FALSE(s.store->state().busy);
    /* Bracketed paste becomes one text notification. */
    s.r->keys("\x1b[200~hello world\x1b[201~");
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"text\",\"text\":\"hello world\"") == 1);
    TEST_ASSERT_NULL_MESSAGE(strstr(s.r->screen().c_str(), "hello world"), s.r->screen().c_str());

    /* Esc unfocuses; the next key reaches the prompt instead. */
    s.r->keys("\x1b");
    s.r->advance(600);
    TEST_ASSERT_FALSE(s.host.find_view("v1")->focused);
    TEST_ASSERT_TRUE(s.cap.count("\"kind\":\"focus\",\"focused\":false") == 1);
    TEST_ASSERT_FALSE(s.store->state().focused_view.has_value());
    const int keys_before = s.cap.count("\"kind\":\"key\"");
    s.r->keys("q");
    TEST_ASSERT_EQUAL_INT(keys_before, s.cap.count("\"kind\":\"key\""));
}

static void test_root_ctrl_c_is_never_forwarded(void) {
    /* Ctrl+C/Z/\ raise their signals from Root; catch them all so the test
     * process neither dies nor stops, and count each one. */
    struct sigaction saved_int {}, saved_quit {}, saved_tstp {};
    sigaction(SIGINT, nullptr, &saved_int);
    sigaction(SIGQUIT, nullptr, &saved_quit);
    sigaction(SIGTSTP, nullptr, &saved_tstp);
    static volatile sig_atomic_t g_signals[3] = {0, 0, 0};
    g_signals[0] = 0;
    g_signals[1] = 0;
    g_signals[2] = 0;
    struct sigaction handler {};
    handler.sa_handler = [](int sig) {
        if (sig == SIGINT) g_signals[0] = g_signals[0] + 1;
        else if (sig == SIGQUIT) g_signals[1] = g_signals[1] + 1;
        else if (sig == SIGTSTP) g_signals[2] = g_signals[2] + 1;
    };
    sigemptyset(&handler.sa_mask);
    sigaction(SIGINT, &handler, nullptr);
    sigaction(SIGQUIT, &handler, nullptr);
    sigaction(SIGTSTP, &handler, nullptr);

    Scene s;
    s.open();
    s.click_view();
    TEST_ASSERT_TRUE(s.host.find_view("v1")->focused);
    s.r->keys("\x03");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)g_signals[0], "Ctrl+C did not raise SIGINT");
    TEST_ASSERT_EQUAL_INT(0, s.cap.count("\"kind\":\"key\",\"key\":\"c\""));
    /* Ctrl+\ and Ctrl+Z likewise stay with the signals, not the view. */
    s.r->keys("\x1c");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)g_signals[1], "Ctrl+\\ did not raise SIGQUIT");
    TEST_ASSERT_EQUAL_INT(0, s.cap.count("\"kind\":\"key\",\"key\":\"\\\\\""));
    s.r->keys("\x1a");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, (int)g_signals[2], "Ctrl+Z did not raise SIGTSTP");
    TEST_ASSERT_EQUAL_INT(0, s.cap.count("\"kind\":\"key\",\"key\":\"z\""));
    /* The view keeps the focus and still gets ordinary keys. */
    TEST_ASSERT_TRUE(s.host.find_view("v1")->focused);
    s.r->keys("k");
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"key\",\"key\":\"k\""));
    sigaction(SIGINT, &saved_int, nullptr);
    sigaction(SIGQUIT, &saved_quit, nullptr);
    sigaction(SIGTSTP, &saved_tstp, nullptr);
}

static void test_root_wheel_unfocused_scrolls_transcript_focused_forwards(void) {
    Scene s({40, 14});
    /* Fill the transcript so a wheel can scroll it, then open the block at
     * the bottom where it is on screen. */
    for (int i = 0; i < 30; i++)
        s.store->dispatch([i](AppState& st) { reduce(st, ev::Notice{Level::Info, "pad" + std::to_string(i)}, 0); });
    s.r->advance(0);
    s.open();
    TEST_ASSERT_NULL_MESSAGE(strstr(s.r->screen().c_str(), "Jump to latest"), s.r->screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(s.visible().h > 0, s.r->screen().c_str());

    /* Focused: a wheel on the block is forwarded and the transcript does not
     * move. */
    s.click_view();
    TEST_ASSERT_TRUE(s.host.find_view("v1")->focused);
    const std::string before = s.r->screen();
    const Rect v = s.visible();
    s.wheel(MouseEvent::WheelUp, v.x + 1, v.y + 1);
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"wheel\",\"x\":1.5,\"y\":1.5,\"dx\":0,\"dy\":-1"));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(before.c_str(), s.r->screen().c_str(), "the focused wheel scrolled the transcript");
    TEST_ASSERT_NULL_MESSAGE(strstr(s.r->screen().c_str(), "Jump to latest"), s.r->screen().c_str());

    /* A wheel outside the block is the transcript's even while focused. */
    const int col = v.x + v.w;
    const int row = v.y;
    s.wheel(MouseEvent::WheelUp, col, row);
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"wheel\""));
    TEST_ASSERT_TRUE_MESSAGE(strstr(s.r->screen().c_str(), "Jump to latest") != nullptr, s.r->screen().c_str());

    /* Unfocused: a wheel on the block scrolls the transcript instead. */
    s.click(39, 0);
    TEST_ASSERT_FALSE(s.host.find_view("v1")->focused);
    const Rect w = s.visible();
    TEST_ASSERT_TRUE_MESSAGE(w.h > 0, s.r->screen().c_str());
    const std::string scrolled = s.r->screen();
    s.wheel(MouseEvent::WheelDown, w.x + 1, w.y + 1);
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"wheel\""));
    TEST_ASSERT_FALSE(s.r->screen() == scrolled);
}

static void test_root_tab_stays_local_and_focused_pointer_is_not_a_selection(void) {
    Scene s;
    s.open();
    s.click_view();
    TEST_ASSERT_TRUE(s.host.find_view("v1")->focused);
    /* Tab is a global keymap chord (focus.next): it stays local, never a key
     * notification. */
    s.r->keys("\t");
    TEST_ASSERT_EQUAL_INT(0, s.cap.count("\"kind\":\"key\",\"key\":\"tab\""));

    /* A press-drag-release on the focused block is three pointer
     * notifications, not a text selection. */
    const Rect v = s.visible();
    const std::string ctrl_before = s.r->vt().clipboard();
    const std::string at = std::to_string(v.x + 1) + ";" + std::to_string(v.y + 1);
    const std::string to = std::to_string(v.x + 3) + ";" + std::to_string(v.y + 2);
    s.r->keys("\x1b[<0;" + at + "M\x1b[<32;" + to + "M\x1b[<0;" + to + "m");
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"pointer\",\"action\":\"press\",\"x\":0.5,\"y\":0.5"));
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"pointer\",\"action\":\"move\",\"x\":2.5,\"y\":1.5"));
    TEST_ASSERT_EQUAL_INT(1, s.cap.count("\"kind\":\"pointer\",\"action\":\"release\",\"x\":2.5,\"y\":1.5"));
    TEST_ASSERT_EQUAL_STRING(ctrl_before.c_str(), s.r->vt().clipboard().c_str());
}

static void test_root_click_outside_unfocuses_and_reducer_tracks_focus(void) {
    Scene s;
    s.open();
    s.click_view();
    TEST_ASSERT_TRUE(s.store->state().focused_view == "v1");
    /* A press well outside the block drops the focus (and the app's mirror). */
    s.click(35, 9);
    TEST_ASSERT_FALSE(s.host.find_view("v1")->focused);
    TEST_ASSERT_FALSE(s.store->state().focused_view.has_value());
    TEST_ASSERT_FALSE(s.store->state().media_views.at("v1").focused);

    /* Closing the focused view also clears focused_view (the /clear path
       closes every view through the same reducer event). */
    s.click_view();
    TEST_ASSERT_TRUE(s.store->state().focused_view == "v1");
    s.store->dispatch([](AppState& st) { reduce(st, ev::MediaClose{"v1", ""}, 0); });
    s.r->advance(0);
    TEST_ASSERT_FALSE(s.store->state().focused_view.has_value());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_wheel_translation_table);
    RUN_TEST(test_key_mapping_table);
    RUN_TEST(test_reserved_keys_never_forwarded);
    RUN_TEST(test_pointer_translation_and_coordinates);
    RUN_TEST(test_clipped_view_coordinates_start_at_visible_top);
    RUN_TEST(test_focus_and_page_input_lines);
    RUN_TEST(test_route_input_requires_focus_and_visible_rect);
    RUN_TEST(test_focus_is_exclusive_and_input_goes_to_focused_plugin);
    RUN_TEST(test_four_view_cap);
    RUN_TEST(test_close_all_views_sends_close_and_deletes_images);
    RUN_TEST(test_root_routes_keys_and_paste_to_focused_view);
    RUN_TEST(test_root_ctrl_c_is_never_forwarded);
    RUN_TEST(test_root_wheel_unfocused_scrolls_transcript_focused_forwards);
    RUN_TEST(test_root_tab_stays_local_and_focused_pointer_is_not_a_selection);
    RUN_TEST(test_root_click_outside_unfocuses_and_reducer_tracks_focus);
    return UNITY_END();
}
