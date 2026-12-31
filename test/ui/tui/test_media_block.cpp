#include "unity.h"
#include "ui/tui/components/media_block.hpp"
#include "ui/tui/core/hooks.hpp"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/media/kitty_graphics.hpp"
#include "ui/tui/render/painter.hpp"
#include "ui/tui/style/theme.hpp"
#include "ui/tui/testing.hpp"

#include <optional>
#include <string>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static bool has_text(const CellBuffer& c, const char* needle) {
    for (int y = 0; y < c.height(); y++) {
        if (c.row_text(y).find(needle) != std::string::npos) return true;
    }
    return false;
}

static void test_fallback_text_and_title(void) {
    CellBuffer c = render_to_cells(
        MediaBlock({.title = "Chart", .cols = 42, .rows = 6, .graphics_supported = false}), 42);
    TEST_ASSERT_EQUAL_INT(6, c.height());
    TEST_ASSERT_TRUE(has_text(c, "Chart"));
    TEST_ASSERT_TRUE(has_text(c, "[media: Chart]"));
    TEST_ASSERT_TRUE(has_text(c, "graphics not supported in this terminal"));
    TEST_ASSERT_FALSE(has_text(c, "loading"));

    CellBuffer pending = render_to_cells(
        MediaBlock({.title = "Chart", .cols = 42, .rows = 6, .graphics_supported = true, .has_frame = false}), 42);
    TEST_ASSERT_TRUE(has_text(pending, "Chart"));
    TEST_ASSERT_TRUE(has_text(pending, "[media: Chart]"));
    TEST_ASSERT_TRUE(has_text(pending, "loading…"));
    TEST_ASSERT_FALSE(has_text(pending, "graphics not supported"));

    CellBuffer live = render_to_cells(
        MediaBlock({.title = "Chart", .cols = 42, .rows = 6, .graphics_supported = true, .has_frame = true}), 42);
    TEST_ASSERT_TRUE(has_text(live, "Chart"));
    TEST_ASSERT_FALSE(has_text(live, "[media:"));
    TEST_ASSERT_FALSE(has_text(live, "loading"));
}

static void test_focus_border_uses_accent(void) {
    const CellBuffer off = render_to_cells(MediaBlock({.title = "T", .cols = 10, .rows = 4}), 10);
    TEST_ASSERT_TRUE(off.at(0, 0).style.dim);
    TEST_ASSERT_TRUE(off.at(0, 0).style.fg == Color{});

    const CellBuffer on = render_to_cells(MediaBlock({.title = "T", .cols = 10, .rows = 4, .focused = true}), 10);
    TEST_ASSERT_TRUE(on.at(0, 0).style.fg == Color::ansi(6));
    TEST_ASSERT_FALSE(on.at(0, 0).style.dim);
    TEST_ASSERT_EQUAL_STRING("┌────────┐", on.row_text(0).c_str());
    TEST_ASSERT_EQUAL_STRING("└────────┘", on.row_text(3).c_str());
    /* The title row is the second focus cue: accent, bold, inverse. A block
     * tall enough to show the title beside the fallback lines (6 rows: title,
     * [media: …], loading…, one blank). */
    const CellBuffer title_on = render_to_cells(MediaBlock({.title = "T", .cols = 10, .rows = 6, .focused = true}), 10);
    const CellBuffer title_off = render_to_cells(MediaBlock({.title = "T", .cols = 10, .rows = 6}), 10);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("│T       │", title_on.row_text(1).c_str(), title_on.row_text(1).c_str());
    TEST_ASSERT_TRUE(title_on.at(1, 1).style.inverse);
    TEST_ASSERT_TRUE(title_on.at(1, 1).style.bold);
    TEST_ASSERT_TRUE(title_on.at(1, 1).style.fg == Color::ansi(6));
    TEST_ASSERT_FALSE(title_off.at(1, 1).style.inverse);
    TEST_ASSERT_FALSE(title_off.at(1, 1).style.bold);
}

static void test_block_size_is_cols_by_rows(void) {
    const CellBuffer c = render_to_cells(MediaBlock({.title = "T", .cols = 12, .rows = 5}), 20);
    TEST_ASSERT_EQUAL_INT(5, c.height());
    TEST_ASSERT_EQUAL_STRING("┌──────────┐", c.row_text(0).c_str());
    TEST_ASSERT_EQUAL_STRING("└──────────┘", c.row_text(4).c_str());
    TEST_ASSERT_EQUAL_INT(20, c.width());
}

static Element scroll_scene(int scroll, const void* tag, int block_cols) {
    return Box({.direction = FlexDirection::Column,
                .width = Dim::pct(100),
                .height = Dim::cells(10),
                .overflow = Overflow::Hidden,
                .scroll_y = scroll},
               {Box({.shrink = 0, .height = Dim::cells(3)}),
                MediaBlock({.title = "Chart", .cols = block_cols, .rows = 4, .tag = tag}),
                Box({.shrink = 0, .height = Dim::cells(8)})});
}

static MediaGeometrySet paint_scene(Element root, int cols, int rows) {
    Scheduler sched([] { return int64_t{0}; });
    Tree tree(sched, theme_default(), {cols, rows});
    tree.set_root(std::move(root));
    tree.render();
    tree.layout(cols, std::optional<int>(rows));
    CellBuffer buf(cols, rows);
    MediaGeometrySet geometry;
    paint(tree.root_instance(), theme_default(), buf, &geometry);
    return geometry;
}

static void test_painter_records_scroll_applied_rect_and_clip(void) {
    int tag = 0;
    MediaGeometrySet g = paint_scene(scroll_scene(0, &tag, 4), 20, 10);
    TEST_ASSERT_EQUAL_UINT(1, g.entries.size());
    const MediaGeometryEntry* e = g.find(&tag);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE((e->abs_rect == Rect{0, 3, 4, 4}));
    TEST_ASSERT_TRUE((e->clip == Rect{0, 0, 20, 10}));

    g = paint_scene(scroll_scene(2, &tag, 4), 20, 10);
    e = g.find(&tag);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE((e->abs_rect == Rect{0, 1, 4, 4}));
    TEST_ASSERT_TRUE((e->clip == Rect{0, 0, 20, 10}));
}

static void test_partially_clipped_block_reports_visible_rect(void) {
    int tag = 0;
    const MediaGeometrySet g = paint_scene(scroll_scene(4, &tag, 4), 20, 10);
    const MediaGeometryEntry* e = g.find(&tag);
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_TRUE((e->abs_rect == Rect{0, -1, 4, 4}));
    TEST_ASSERT_TRUE((e->abs_rect.intersect(e->clip) == Rect{0, 0, 4, 3}));
    TEST_ASSERT_TRUE(media_block_at(g, {0, 0}) == &tag);
    TEST_ASSERT_TRUE(media_block_at(g, {0, 2}) == &tag);
    TEST_ASSERT_TRUE(media_block_at(g, {0, 3}) == nullptr);
    TEST_ASSERT_TRUE(media_block_at(g, {4, 0}) == nullptr);
}

static MediaHostConfig kitty_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

/* Mirrors Root::frame(): lay out, paint (filling geometry), pump, then emit the
 * overlay from the same geometry in the same pass. */
static std::string plan_scene(FrameHost& host, int scroll, const void* tag, uint64_t now) {
    Scheduler sched([] { return int64_t{0}; });
    Tree tree(sched, theme_default(), {20, 10});
    tree.set_root(scroll_scene(scroll, tag, 10));
    tree.render();
    tree.layout(20, std::optional<int>(10));
    CellBuffer buf(20, 10);
    MediaGeometrySet geometry;
    paint(tree.root_instance(), theme_default(), buf, &geometry);
    const CellMetrics metrics{20, 10, 200, 200};  // 10 x 20 px cells
    host.pump(now, geometry, theme_default(), metrics);
    Writer w(TermStyleCaps{});
    FrameHostOverlay overlay(host, geometry, theme_default());
    overlay.emit(w);
    return w.out();
}

static bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

static void test_move_reflected_in_same_frames_overlay(void) {
    FrameHost host(kitty_config(), {});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 10, 4));
    const void* tag = host.view_tag("v1");
    TEST_ASSERT_NOT_NULL(tag);

    const std::string first = plan_scene(host, 0, tag, 0);
    TEST_ASSERT_EQUAL_STRING(probe_query().c_str(), first.c_str());
    host.on_apc(ApcEvent{"Gi=31;OK"});
    plan_scene(host, 0, tag, 0);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, "AAAA", 100, 80, 10, 4));
    const std::string placed = plan_scene(host, 0, tag, 0);
    TEST_ASSERT_TRUE(contains(placed, "\x1b[4;1H"));  // block abs y = 3
    TEST_ASSERT_TRUE(contains(placed, "a=p,q=2,i=1000,p=1,c=10,r=4"));
    TEST_ASSERT_FALSE(contains(placed, "x="));

    /* A scroll change re-places in the same frame, not one frame later. */
    const std::string moved = plan_scene(host, 2, tag, 0);
    TEST_ASSERT_TRUE(contains(moved, "\x1b[2;1H"));
    TEST_ASSERT_FALSE(contains(moved, "\x1b[4;1H"));
    TEST_ASSERT_TRUE(contains(moved, "a=p,q=2,i=1000,p=1,c=10,r=4"));

    /* Partially clipped: one row hidden above, source rect trimmed by 1x20 px. */
    const std::string clipped = plan_scene(host, 4, tag, 0);
    TEST_ASSERT_TRUE(contains(clipped, "\x1b[1;1H"));
    TEST_ASSERT_TRUE(contains(clipped, "a=p,q=2,i=1000,p=1,c=10,r=3,x=0,y=20,w=100,h=60"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fallback_text_and_title);
    RUN_TEST(test_focus_border_uses_accent);
    RUN_TEST(test_block_size_is_cols_by_rows);
    RUN_TEST(test_painter_records_scroll_applied_rect_and_clip);
    RUN_TEST(test_partially_clipped_block_reports_visible_rect);
    RUN_TEST(test_move_reflected_in_same_frames_overlay);
    return UNITY_END();
}
