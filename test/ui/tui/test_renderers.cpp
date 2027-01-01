#include "unity.h"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/render/fullscreen_renderer.hpp"
#include "ui/tui/render/inline_renderer.hpp"
#include "ui/tui/term/backend.hpp"
#include "vt_screen.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using tui::CellBuffer;
using tui::CellMetrics;
using tui::FrameHost;
using tui::FrameHostOverlay;
using tui::FrameIngestResult;
using tui::MemoryBackend;
using tui::MediaGeometrySet;
using tui::MediaHostConfig;
using tui::Point;
using tui::Rect;
using tui::test::VtScreen;

static const tui::TermStyleCaps kCaps{tui::ColorDepth::Ansi16, true};

static CellBuffer rows(int w, std::vector<std::string> lines) {
    CellBuffer b(w, (int)lines.size());
    for (int y = 0; y < (int)lines.size(); y++) b.put_text(0, y, lines[y], {}, {0, 0, w, b.height()});
    return b;
}

/* Feeds everything the backend received since the last call into the screen. */
static void pump(MemoryBackend& m, VtScreen& s, size_t& seen) {
    s.feed(std::string_view(m.bytes).substr(seen));
    seen = m.bytes.size();
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0, s.errors().size(), s.errors().empty() ? "" : s.errors()[0].c_str());
}

static size_t without_sync(const std::string& frame) {
    size_t n = frame.size();
    for (const char* marker : {"\x1b[?2026h", "\x1b[?2026l"}) {
        if (frame.find(marker) != std::string::npos) n -= 8;
    }
    return n;
}

static void test_first_frame(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("a", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("b", s.row(1).c_str());
}

static void test_small_change_is_small_write(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), std::nullopt);
    pump(m, s, seen);
    r.frame(nullptr, rows(20, {"a", "bb"}), std::nullopt);
    const std::string second = m.bytes.substr(seen);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("bb", s.row(1).c_str());
    TEST_ASSERT_TRUE_MESSAGE(without_sync(second) < 20, second.c_str());
}

static void test_commit_goes_above_live_region(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    CellBuffer c1 = rows(20, {"c1"});
    r.frame(&c1, rows(20, {"a"}), std::nullopt);
    pump(m, s, seen);
    CellBuffer c2 = rows(20, {"c2"});
    r.frame(&c2, rows(20, {"a"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("c1", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("c2", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("a", s.row(2).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(3).c_str());
}

static void test_shrink_clears_freed_rows(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"x", "y", "z"}), std::nullopt);
    r.frame(nullptr, rows(20, {"x"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("x", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(2).c_str());
    r.frame(nullptr, rows(20, {"x", "w"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("w", s.row(1).c_str());
}

static void test_tall_region_clipped_and_resize(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    const CellBuffer six = rows(20, {"L0", "L1", "L2", "L3", "L4", "L5"});
    r.frame(nullptr, six, std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("L2", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("L5", s.row(3).c_str());

    m.set_size({10, 3});
    s.resize(10, 3);
    r.on_resize({10, 3});
    r.frame(nullptr, rows(10, {"L0", "L1", "L2", "L3", "L4", "L5"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("L4", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("L5", s.row(1).c_str());
    TEST_ASSERT_EQUAL_STRING("", s.row(2).c_str());
}

static void test_cursor_placement(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"> hi", "footer"}), Point{4, 0});
    pump(m, s, seen);
    TEST_ASSERT_TRUE((s.cursor() == Point{4, 0}));
    TEST_ASSERT_TRUE(s.cursor_visible());
    r.frame(nullptr, rows(20, {"> hiy", "footer"}), Point{5, 0});
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("> hiy", s.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("footer", s.row(1).c_str());
    TEST_ASSERT_TRUE((s.cursor() == Point{5, 0}));
}

static void test_teardown_leaves_cursor_below(void) {
    MemoryBackend m({20, 5}, kCaps);
    VtScreen s(20, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(20, {"a", "b"}), Point{0, 0});
    r.teardown();
    pump(m, s, seen);
    TEST_ASSERT_TRUE((s.cursor() == Point{0, 2}));
    TEST_ASSERT_TRUE(s.cursor_visible());
}

static void test_fullscreen(void) {
    MemoryBackend m({10, 3}, kCaps);
    VtScreen s(10, 3);
    size_t seen = 0;
    s.feed("shell");
    tui::FullscreenRenderer f(m);
    f.enter();
    f.frame(rows(10, {"", "  mid", ""}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(s.alt_screen());
    TEST_ASSERT_TRUE(s.mouse());
    TEST_ASSERT_EQUAL_STRING("  mid", s.row(1).c_str());
    f.frame(rows(10, {"top", "  mid", ""}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("top", s.row(0).c_str());
    f.leave();
    pump(m, s, seen);
    TEST_ASSERT_FALSE(s.alt_screen());
    TEST_ASSERT_FALSE(s.mouse());
    TEST_ASSERT_EQUAL_STRING("shell", s.row(0).c_str());
}

static void test_full_rows_keep_last_column(void) {
    MemoryBackend m({5, 5}, kCaps);
    VtScreen s(5, 5);
    size_t seen = 0;
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(5, {"a"}), std::nullopt);
    r.frame(nullptr, rows(5, {"a", "vwxyz"}), std::nullopt);
    pump(m, s, seen);
    TEST_ASSERT_EQUAL_STRING("vwxyz", s.row(1).c_str());

    MemoryBackend fm({5, 3}, kCaps);
    VtScreen fs(5, 3);
    size_t fseen = 0;
    tui::FullscreenRenderer f(fm);
    f.enter();
    f.frame(rows(5, {"abcde", "12345"}), std::nullopt);
    pump(fm, fs, fseen);
    TEST_ASSERT_EQUAL_STRING("abcde", fs.row(0).c_str());
    TEST_ASSERT_EQUAL_STRING("12345", fs.row(1).c_str());
}

static void test_resize_counts_wrap_segments_before_cursor(void) {
    MemoryBackend m({10, 5}, kCaps);
    tui::InlineRenderer r(m);
    r.frame(nullptr, rows(10, {"aaaaaaaaaa", "bbbbbbbbbb"}), std::nullopt);
    m.bytes.clear();
    m.set_size({6, 5});
    r.on_resize({6, 5});
    r.frame(nullptr, rows(6, {"aaaaaa"}), std::nullopt);
    TEST_ASSERT_EQUAL_STRING("\x1b[?2026h\x1b[?25l\x1b[3A", m.bytes.substr(0, 18).c_str());
}

static MediaHostConfig kitty_media_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

static void test_media_placements_inside_sync_block(void) {
    MemoryBackend m({20, 8}, kCaps);
    VtScreen s(20, 8);
    size_t seen = 0;
    FrameHost host(kitty_media_config(), {});
    tui::FullscreenRenderer f(m);
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    geo.add(host.view_tag("v1"), {2, 1, 10, 4}, {0, 0, 20, 8});
    const CellMetrics metrics{20, 8, 200, 160};  // 10 x 20 px cells
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    FrameHostOverlay overlay(host, geo, tui::theme_default());

    const std::vector<Rect> touched = f.frame(rows(20, {"top"}), std::nullopt, &overlay);
    TEST_ASSERT_TRUE(touched.empty());
    pump(m, s, seen);
    const std::string frame = m.bytes;
    /* PNG passthrough is the only transmit form: no raw f=24/f=32 escape. */
    TEST_ASSERT_TRUE(frame.find("a=t,f=100") != std::string::npos);
    TEST_ASSERT_TRUE(frame.find("a=t,f=24") == std::string::npos);
    TEST_ASSERT_TRUE(frame.find("a=t,f=32") == std::string::npos);
    const size_t begin = frame.find("\x1b[?2026h");
    const size_t cell = frame.find("top");
    const size_t place = frame.find("a=p");
    const size_t end = frame.find("\x1b[?2026l");
    TEST_ASSERT_TRUE(begin != std::string::npos);
    TEST_ASSERT_TRUE(cell != std::string::npos);
    TEST_ASSERT_TRUE(place != std::string::npos);
    TEST_ASSERT_TRUE(end != std::string::npos);
    TEST_ASSERT_TRUE(begin < cell);
    TEST_ASSERT_TRUE(cell < place);
    TEST_ASSERT_TRUE(place < end);
    TEST_ASSERT_TRUE(frame.find(",p=1,") != std::string::npos);
    const size_t cup = frame.find("\x1b[2;3H");
    TEST_ASSERT_TRUE(cup != std::string::npos);
    TEST_ASSERT_TRUE(cup < place);
    TEST_ASSERT_EQUAL_UINT(2, s.apc_graphics().size());
    TEST_ASSERT_EQUAL_STRING("t", s.apc_graphics()[0].action.c_str());
    const tui::test::ApcGraphics& g = s.apc_graphics().back();
    TEST_ASSERT_EQUAL_STRING("p", g.action.c_str());
    TEST_ASSERT_EQUAL_STRING("1", g.param("p").c_str());
    TEST_ASSERT_EQUAL_STRING("10", g.param("c").c_str());
    TEST_ASSERT_EQUAL_STRING("4", g.param("r").c_str());
    TEST_ASSERT_TRUE((g.cursor == Point{2, 1}));
    TEST_ASSERT_EQUAL_UINT(0, g.payload_len);
}

static void test_media_retransmit_deletes_first_and_repaint_replaces_same_frame(void) {
    MemoryBackend m({20, 8}, kCaps);
    VtScreen s(20, 8);
    size_t seen = 0;
    FrameHost host(kitty_media_config(), {});
    tui::FullscreenRenderer f(m);
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    geo.add(host.view_tag("v1"), {2, 1, 10, 4}, {0, 0, 20, 8});
    const CellMetrics metrics{20, 8, 200, 160};
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    FrameHostOverlay overlay(host, geo, tui::theme_default());
    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    pump(m, s, seen);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 2, "AAAA", 100, 80, 10, 4));
    const size_t mark = m.bytes.size();
    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    const std::string retransmit = m.bytes.substr(mark);
    const size_t del = retransmit.find("a=d,q=2,d=I,i=1000");
    const size_t tx = retransmit.find("a=t");
    const size_t place = retransmit.find("a=p");
    TEST_ASSERT_TRUE(del != std::string::npos);
    TEST_ASSERT_TRUE(tx != std::string::npos);
    TEST_ASSERT_TRUE(place != std::string::npos);
    TEST_ASSERT_TRUE(del < tx);
    TEST_ASSERT_TRUE(tx < place);
    pump(m, s, seen);

    /* A cell written inside the block re-places it in the same frame. */
    const size_t mark2 = m.bytes.size();
    const std::vector<Rect> touched = f.frame(rows(20, {"top", "", "   inside"}), std::nullopt, &overlay);
    TEST_ASSERT_EQUAL_UINT(1, touched.size());
    TEST_ASSERT_TRUE((touched[0] == Rect{3, 2, 6, 1}));
    const std::string repaint = m.bytes.substr(mark2);
    TEST_ASSERT_TRUE(repaint.find("a=p") != std::string::npos);
    pump(m, s, seen);
}

static void test_hidden_view_gets_no_placement(void) {
    FrameHost host(kitty_media_config(), {});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {2, 1, 10, 4}, {0, 0, 20, 8});
    const CellMetrics metrics{20, 8, 200, 160};
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    FrameHostOverlay visible(host, geo, tui::theme_default());
    TEST_ASSERT_EQUAL_UINT(1, visible.view_rects().size());
    tui::Writer first(tui::TermStyleCaps{});
    visible.emit(first);
    TEST_ASSERT_TRUE(first.out().find("a=p") != std::string::npos);

    MediaGeometrySet hidden;
    hidden.add(host.view_tag("v1"), {2, 1, 10, 4}, {0, 8, 20, 0});
    host.pump(0, hidden, tui::theme_default(), metrics);
    FrameHostOverlay overlay(host, hidden, tui::theme_default());
    TEST_ASSERT_TRUE(overlay.view_rects().empty());
    tui::Writer second(tui::TermStyleCaps{});
    overlay.emit(second);
    TEST_ASSERT_TRUE(second.out().find("a=d,q=2,d=I,i=1000") != std::string::npos);
    TEST_ASSERT_TRUE(second.out().find("a=p") == std::string::npos);
}

static void test_no_apc_bytes_without_a_media_block(void) {
    MemoryBackend m({20, 3}, kCaps);
    VtScreen s(20, 3);
    size_t seen = 0;
    FrameHost host(kitty_media_config(), {});
    MediaGeometrySet geo;
    const CellMetrics metrics{20, 3, 200, 60};
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)tui::ProbeState::NotStarted, (int)host.probe_state());
    FrameHostOverlay overlay(host, geo, tui::theme_default());
    TEST_ASSERT_TRUE(overlay.view_rects().empty());
    tui::FullscreenRenderer f(m);
    f.frame(rows(20, {"hello"}), std::nullopt, &overlay);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(m.bytes.find("\x1b_G") == std::string::npos);
    TEST_ASSERT_TRUE(m.bytes.find("\x1b[c") == std::string::npos);
    TEST_ASSERT_EQUAL_STRING("hello", s.row(0).c_str());

    /* enter(), clear() and leave() on an empty host emit no APC bytes either. */
    f.set_overlay(&overlay);
    const size_t mark = m.bytes.size();
    f.enter();
    f.clear();
    f.leave();
    pump(m, s, seen);
    TEST_ASSERT_TRUE(m.bytes.find("\x1b_G", mark) == std::string::npos);
    TEST_ASSERT_TRUE(m.bytes.find("\x1b[c", mark) == std::string::npos);
}

static void test_overlay_delete_all_on_clear_leave_enter(void) {
    FrameHost host(kitty_media_config(), {});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {0, 0, 10, 4}, {0, 0, 20, 8});
    const CellMetrics metrics{20, 8, 200, 160};
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    FrameHostOverlay overlay(host, geo, tui::theme_default());
    MemoryBackend m({20, 8}, kCaps);
    VtScreen s(20, 8);
    size_t seen = 0;
    tui::FullscreenRenderer f(m, &overlay);

    /* No image written yet, so enter() deletes nothing. */
    f.enter();
    pump(m, s, seen);
    TEST_ASSERT_TRUE(m.bytes.find("a=d,q=2,d=A") == std::string::npos);

    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(m.bytes.find("a=p") != std::string::npos);

    /* clear() deletes the placed image and the host forgets it, so the next
     * frame retransmits and re-places it. */
    const size_t after_place = m.bytes.size();
    f.clear();
    pump(m, s, seen);
    const std::string cleared = m.bytes.substr(after_place);
    TEST_ASSERT_TRUE(cleared.find("a=d,q=2,d=A") != std::string::npos);

    const size_t after_clear = m.bytes.size();
    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    const std::string redrawn = m.bytes.substr(after_clear);
    const size_t del = redrawn.find("a=d,q=2,d=I,i=1000");
    const size_t tx = redrawn.find("a=t");
    const size_t place = redrawn.find("a=p");
    TEST_ASSERT_TRUE(del != std::string::npos);
    TEST_ASSERT_TRUE(tx != std::string::npos);
    TEST_ASSERT_TRUE(place != std::string::npos);
    TEST_ASSERT_TRUE(del < tx);
    TEST_ASSERT_TRUE(tx < place);
    pump(m, s, seen);

    /* leave() deletes what the last frame placed. */
    const size_t after_redraw = m.bytes.size();
    f.leave();
    pump(m, s, seen);
    const std::string left = m.bytes.substr(after_redraw);
    const size_t leave_del = left.find("a=d,q=2,d=A");
    const size_t off = left.find("\x1b[<u");
    TEST_ASSERT_TRUE(leave_del != std::string::npos);
    TEST_ASSERT_TRUE(off != std::string::npos);
    TEST_ASSERT_TRUE(leave_del < off);
}

/* --- Scroll ghosting on the terminal model --- */

struct ScreenPlace {
    std::string pid, c, r, x, y, w, h;
    Point cursor{};
    bool operator==(const ScreenPlace&) const = default;
};

/* What the terminal holds after a sequence of frames: image ids present, each
 * image's single placement (kitty replaces a placement with the same image
 * and placement id), and a count of broken invariants: placed before its new
 * transmit, a transmit without a preceding delete of that image, a placement
 * id other than 1, a non-PNG transmit, or an unchanged placement emitted
 * again (a stacked or duplicated placement). */
struct ScreenModel {
    std::set<std::string> present;
    std::map<std::string, ScreenPlace> placed;
    int violations = 0;

    void apply(const std::vector<tui::test::ApcGraphics>& cmds, size_t from) {
        for (size_t i = from; i < cmds.size(); i++) {
            const tui::test::ApcGraphics& g = cmds[i];
            if (g.action == "d") {
                if (g.param("d") == "I") {
                    present.erase(g.param("i"));
                    placed.erase(g.param("i"));
                } else if (g.param("d") == "A") {
                    present.clear();
                    placed.clear();
                }
            } else if (g.action == "t") {
                const std::string id = g.param("i");
                if (present.count(id)) violations++;
                if (g.param("f") != "100") violations++;
                present.insert(id);
                placed.erase(id);
            } else if (g.action == "p") {
                const std::string id = g.param("i");
                if (!present.count(id)) violations++;
                if (g.param("p") != "1") violations++;
                ScreenPlace p{g.param("p"), g.param("c"), g.param("r"), g.param("x"), g.param("y"), g.param("w"), g.param("h"), g.cursor};
                auto it = placed.find(id);
                if (it != placed.end() && it->second == p) violations++;
                placed[id] = p;
            }
        }
    }
};

static ScreenPlace expected_screen_place(int image, Rect abs, Rect clip, int cw, int ch) {
    const Rect vis = abs.intersect(clip);
    ScreenPlace p;
    p.pid = "1";
    p.c = std::to_string(vis.w);
    p.r = std::to_string(vis.h);
    p.cursor = Point{vis.x, vis.y};
    if (vis.x > abs.x || vis.y > abs.y || vis.w < abs.w || vis.h < abs.h) {
        p.x = std::to_string((vis.x - abs.x) * cw);
        p.y = std::to_string((vis.y - abs.y) * ch);
        p.w = std::to_string(vis.w * cw);
        p.h = std::to_string(vis.h * ch);
    }
    return p;
}

/* Two blocks scrolled by one row at a time through a real FullscreenRenderer
 * and VtScreen: every frame's graphics sequence keeps the placement model
 * consistent (no stacking, no duplicate placement, every retransmit deleted
 * first), each step's placement is the clipped visible rect, a block clipped
 * to nothing holds no placement, and scrolling back restores the exact
 * pre-scroll placements. */
static void test_media_scroll_ghosting_through_renderer(void) {
    MemoryBackend m({80, 12}, kCaps);
    VtScreen s(80, 12);
    size_t seen = 0;
    FrameHost host(kitty_media_config(), {});
    tui::FullscreenRenderer f(m);
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "A", 40, 20));
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "B", 40, 10));
    const Rect clip{0, 0, 80, 12};
    auto build = [&](int scroll) {
        geo.clear();
        geo.add(host.view_tag("v1"), {0, -scroll, 40, 20}, clip);
        geo.add(host.view_tag("v2"), {0, 20 - scroll, 40, 10}, clip);
    };
    const CellMetrics metrics{80, 12, 800, 240};  // 10 x 20 px cells
    build(12);
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 400, 400, 40, 20));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v2", 1, "BBBB", 400, 200, 40, 10));

    ScreenModel model;
    size_t gseen = 0;
    auto step = [&](uint64_t now, int scroll) {
        build(scroll);
        host.pump(now, geo, tui::theme_default(), metrics);
        FrameHostOverlay overlay(host, geo, tui::theme_default());
        f.frame(rows(80, {"top"}), std::nullopt, &overlay);
        host.flush_acks();
        pump(m, s, seen);
        model.apply(s.apc_graphics(), gseen);
        gseen = s.apc_graphics().size();
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, model.violations, "placement invariant broken");
        const Rect r1 = Rect{0, -scroll, 40, 20}.intersect(clip);
        const Rect r2 = Rect{0, 20 - scroll, 40, 10}.intersect(clip);
        const bool v1_visible = r1.w > 0 && r1.h > 0;
        const bool v2_visible = r2.w > 0 && r2.h > 0;
        if (!v1_visible) TEST_ASSERT_TRUE_MESSAGE(model.placed.count("1000") == 0, "hidden v1 still placed");
        if (!v2_visible) TEST_ASSERT_TRUE_MESSAGE(model.placed.count("1001") == 0, "hidden v2 still placed");
        if (v1_visible) {
            const ScreenPlace want = expected_screen_place(1000, {0, -scroll, 40, 20}, clip, 10, 20);
            TEST_ASSERT_TRUE_MESSAGE(model.placed.at("1000") == want, "v1 placement off");
        }
        if (v2_visible) {
            const ScreenPlace want = expected_screen_place(1001, {0, 20 - scroll, 40, 10}, clip, 10, 20);
            TEST_ASSERT_TRUE_MESSAGE(model.placed.at("1001") == want, "v2 placement off");
        }
    };

    step(1000, 12);
    const std::map<std::string, ScreenPlace> initial = model.placed;
    TEST_ASSERT_EQUAL_INT(2, (int)initial.size());
    for (int sc = 11; sc >= 0; sc--) step(1000 + (uint64_t)(12 - sc), sc);
    for (int sc = 1; sc <= 30; sc++) step(2000 + (uint64_t)sc, sc);
    TEST_ASSERT_TRUE(model.placed.empty());
    for (int sc = 29; sc >= 12; sc--) step(2100 + (uint64_t)(30 - sc), sc);
    TEST_ASSERT_TRUE(model.placed == initial);
    TEST_ASSERT_EQUAL_UINT(0, s.errors().size());
}

/* A resume re-enters the alternate screen: enter() writes the delete-all
 * after `?1049h`, and the next frame retransmits the placed buffer and
 * re-places it (the resume replay, before any new frame from the plugin). */
static void test_enter_replays_placed_image(void) {
    MemoryBackend m({20, 8}, kCaps);
    VtScreen s(20, 8);
    size_t seen = 0;
    FrameHost host(kitty_media_config(), {});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    MediaGeometrySet geo;
    geo.add(host.view_tag("v1"), {0, 0, 10, 4}, {0, 0, 20, 8});
    const CellMetrics metrics{20, 8, 200, 160};
    host.pump(0, geo, tui::theme_default(), metrics);
    host.on_apc(tui::ApcEvent{"Gi=31;OK"});
    host.pump(0, geo, tui::theme_default(), metrics);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    FrameHostOverlay overlay(host, geo, tui::theme_default());
    tui::FullscreenRenderer f(m, &overlay);
    f.enter();
    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(m.bytes.find("a=p") != std::string::npos);

    const size_t mark = m.bytes.size();
    f.enter();  // resume: the alt screen is entered again
    const std::string enter = m.bytes.substr(mark);
    const size_t on = enter.find("\x1b[?1049h");
    const size_t erase = enter.find("a=d,q=2,d=A");
    TEST_ASSERT_TRUE(on != std::string::npos);
    TEST_ASSERT_TRUE(erase != std::string::npos);
    TEST_ASSERT_TRUE(on < erase);
    pump(m, s, seen);

    const size_t frame_mark = m.bytes.size();
    f.frame(rows(20, {"top", "", ""}), std::nullopt, &overlay);
    const std::string replay = m.bytes.substr(frame_mark);
    const size_t del = replay.find("a=d,q=2,d=I,i=1000");
    const size_t tx = replay.find("a=t,f=100");
    const size_t place = replay.find("a=p,q=2,i=1000");
    TEST_ASSERT_TRUE(del != std::string::npos);
    TEST_ASSERT_TRUE(tx != std::string::npos);
    TEST_ASSERT_TRUE(place != std::string::npos);
    TEST_ASSERT_TRUE(del < tx);
    TEST_ASSERT_TRUE(tx < place);
    pump(m, s, seen);
    TEST_ASSERT_TRUE(s.alt_screen());
    const std::vector<tui::test::ApcGraphics>& graphics = s.apc_graphics();
    TEST_ASSERT_EQUAL_STRING("t", graphics[graphics.size() - 2].action.c_str());
    TEST_ASSERT_EQUAL_STRING("p", graphics.back().action.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_first_frame);
    RUN_TEST(test_small_change_is_small_write);
    RUN_TEST(test_commit_goes_above_live_region);
    RUN_TEST(test_shrink_clears_freed_rows);
    RUN_TEST(test_tall_region_clipped_and_resize);
    RUN_TEST(test_cursor_placement);
    RUN_TEST(test_teardown_leaves_cursor_below);
    RUN_TEST(test_fullscreen);
    RUN_TEST(test_full_rows_keep_last_column);
    RUN_TEST(test_resize_counts_wrap_segments_before_cursor);
    RUN_TEST(test_media_placements_inside_sync_block);
    RUN_TEST(test_media_retransmit_deletes_first_and_repaint_replaces_same_frame);
    RUN_TEST(test_hidden_view_gets_no_placement);
    RUN_TEST(test_no_apc_bytes_without_a_media_block);
    RUN_TEST(test_overlay_delete_all_on_clear_leave_enter);
    RUN_TEST(test_enter_replays_placed_image);
    RUN_TEST(test_media_scroll_ghosting_through_renderer);
    return UNITY_END();
}
