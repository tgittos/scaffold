#include "unity.h"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/media/kitty_graphics.hpp"

#include <string>
#include <utility>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static const CellMetrics kMetrics{80, 24, 800, 480};  // 10 x 20 px cells

struct Capture {
    std::vector<std::pair<std::string, std::string>> notes;

    int count(const char* method) const {
        const std::string needle = std::string("\"method\":\"") + method + "\"";
        int n = 0;
        for (const auto& note : notes) {
            if (note.second.find(needle) != std::string::npos) n++;
        }
        return n;
    }

    const std::string* find(const char* method) const {
        const std::string needle = std::string("\"method\":\"") + method + "\"";
        for (const auto& note : notes) {
            if (note.second.find(needle) != std::string::npos) return &note.second;
        }
        return nullptr;
    }
};

static void capture_notify(void* ctx, const char* plugin, const char* json) {
    static_cast<Capture*>(ctx)->notes.push_back({plugin, json});
}

static MediaHostConfig kitty_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

static MediaHostConfig plain_config() {
    MediaHostConfig c;
    c.terminal_graphics = false;
    return c;
}

static void pump_once(FrameHost& host, uint64_t now, const MediaGeometrySet& geo,
                      const CellMetrics& metrics = kMetrics) {
    host.pump(now, geo, theme_default(), metrics);
}

static std::string plan_once(FrameHost& host, const MediaGeometrySet& geo) {
    Writer w(TermStyleCaps{});
    host.plan(w, geo, theme_default());
    return w.out();
}

static void show_view(FrameHost& host, MediaGeometrySet& geo, const char* view = "v1") {
    geo.add(host.view_tag(view), {0, 0, 40, 20}, {0, 0, 80, 24});
}

static void resolve_kitty(FrameHost& host, const MediaGeometrySet& geo, uint64_t now = 0) {
    pump_once(host, now, geo);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    pump_once(host, now, geo);
}

static ImageBuffer png_buffer(int width, int height, const char* base64 = "AAAA") {
    ImageBuffer b;
    b.width = width;
    b.height = height;
    b.base64 = base64;
    return b;
}

static bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

static void test_lifecycle_probe_gating_and_ack_timing(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;

    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);

    // First pump starts the probe; nothing is sent to the plugin yet.
    pump_once(host, 0, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::Pending, (int)host.probe_state());
    TEST_ASSERT_EQUAL_INT(0, (int)cap.notes.size());
    // The plan writes exactly the probe query.
    TEST_ASSERT_EQUAL_STRING(probe_query().c_str(), plan_once(host, geo).c_str());

    // Still gated while the probe has not resolved.
    pump_once(host, 50, geo);
    TEST_ASSERT_EQUAL_INT(0, (int)cap.notes.size());

    // The graphics reply resolves it; media/theme precedes the single media/ready.
    host.on_apc(ApcEvent{"Gi=31;OK"});
    pump_once(host, 50, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::Kitty, (int)host.probe_state());
    TEST_ASSERT_EQUAL_INT(2, (int)cap.notes.size());
    TEST_ASSERT_EQUAL_STRING("plug", cap.notes[0].first.c_str());
    TEST_ASSERT_TRUE(contains(cap.notes[0].second, "\"method\":\"media/theme\""));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"method\":\"media/ready\""));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"view\":\"v1\""));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"cols\":40,\"rows\":20"));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"pixels\":{\"cw\":10,\"ch\":20}"));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"terminal\":{\"cols\":80,\"rows\":24}"));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"graphics\":\"kitty\",\"remote\":false,\"shm\":false,\"raw\":false,\"png\":true"));
    // Exactly one ready, and no probe again.
    pump_once(host, 60, geo);
    TEST_ASSERT_EQUAL_INT(2, (int)cap.notes.size());
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    // Ingest posts the frame into pending, no ack yet and no placement yet.
    const ImageBuffer ref = png_buffer(400, 400);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 7, png_buffer(400, 400), 40, 20));
    TEST_ASSERT_EQUAL_INT(0, (int)host.take_acks().size());
    const MediaView* view = host.find_view("v1");
    TEST_ASSERT_TRUE(view != nullptr);
    TEST_ASSERT_TRUE(view->has_pending);
    TEST_ASSERT_FALSE(view->placement.valid);

    // The plan transmits and places; the ack is queued only after that write.
    const std::string expected = transmit_png(1000, ref.base64) + "\x1b[1;1H" + place(1000, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_TRUE(contains(expected, "a=t,f=100,"));
    TEST_ASSERT_FALSE(contains(expected, "f=24"));
    TEST_ASSERT_FALSE(contains(expected, "f=32"));
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_EQUAL_STRING("plug", acks[0].plugin.c_str());
    TEST_ASSERT_EQUAL_STRING("v1", acks[0].view.c_str());
    TEST_ASSERT_TRUE(acks[0].frame == 7);
    TEST_ASSERT_TRUE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
    TEST_ASSERT_EQUAL_INT((int)MediaViewState::Live, (int)host.find_view("v1")->state);
    TEST_ASSERT_FALSE(host.find_view("v1")->has_pending);
    TEST_ASSERT_TRUE(host.find_view("v1")->image_present);

    // Unchanged geometry and pixels emit nothing.
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_INT(0, (int)host.take_acks().size());

    // Closing deletes the image and releases the view.
    host.close_view("v1");
    TEST_ASSERT_EQUAL_STRING(delete_image(1000).c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_INT(0, (int)host.take_acks().size());
    TEST_ASSERT_EQUAL_INT(0, (int)host.view_count());
}

static void test_hidden_view_frame_is_dropped_without_placement(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));

    // Opened off-screen: ready is sent, then activity hidden.
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(*cap.find("media/activity"), "\"activity\":\"hidden\""));

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedHidden,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400), 40, 20));
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 1);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_FALSE(acks[0].credit);
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    // Visible: frame places, then hiding deletes its image.
    show_view(host, geo);
    pump_once(host, 90, geo);
    TEST_ASSERT_EQUAL_INT(2, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"visible\""));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400), 40, 20));
    TEST_ASSERT_TRUE(contains(plan_once(host, geo), "\x1b_Ga=p,"));
    acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 2 && acks[0].shown && acks[0].credit);

    geo.clear();
    pump_once(host, 100, geo);
    TEST_ASSERT_EQUAL_STRING(delete_image(1000).c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedHidden,
                          (int)host.ingest_image("v1", 3, png_buffer(400, 400), 40, 20));
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
    acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 3 && !acks[0].shown && !acks[0].credit);
}

static void test_superseded_pending_frame_acked_false_true(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    TEST_ASSERT_EQUAL_INT(0, (int)host.take_acks().size());
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400, "BBBB"), 40, 20));
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 1);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);

    const std::string out = plan_once(host, geo);
    TEST_ASSERT_TRUE(contains(out, transmit_png(1000, "BBBB").c_str()));
    acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 2);
    TEST_ASSERT_TRUE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
}

static void test_close_with_pending_acks_false_false_and_deletes(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400), 40, 20));
    plan_once(host, geo);
    host.take_acks();

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400), 40, 20));
    host.close_view("v1");
    TEST_ASSERT_EQUAL_STRING(delete_image(1000).c_str(), plan_once(host, geo).c_str());
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 2);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_FALSE(acks[0].credit);
    TEST_ASSERT_EQUAL_INT(0, (int)host.view_count());
}

static std::string ready_json_for(MediaHostConfig cfg, Capture& cap, MediaCaps* caps_out) {
    FrameHost host(cfg, {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    pump_once(host, 0, geo);
    if (host.probe_state() == ProbeState::Pending) {
        host.on_apc(ApcEvent{"Gi=31;OK"});
        pump_once(host, 0, geo);
    }
    *caps_out = host.caps();
    const std::string* ready = cap.find("media/ready");
    TEST_ASSERT_TRUE(ready != nullptr);
    return *ready;
}

static void test_caps_decision_table(void) {
    {
        Capture cap;
        MediaCaps caps;
        const std::string ready = ready_json_for(kitty_config(), cap, &caps);
        TEST_ASSERT_TRUE(caps.graphics_kitty && !caps.remote && !caps.shm && !caps.raw && caps.png);
        TEST_ASSERT_TRUE(contains(ready, "\"graphics\":\"kitty\",\"remote\":false,\"shm\":false,\"raw\":false,\"png\":true"));
    }
    {
        Capture cap;
        MediaHostConfig cfg = kitty_config();
        cfg.remote = true;
        MediaCaps caps;
        const std::string ready = ready_json_for(cfg, cap, &caps);
        TEST_ASSERT_TRUE(caps.graphics_kitty && caps.remote && !caps.shm && !caps.raw && caps.png);
        TEST_ASSERT_TRUE(contains(ready, "\"graphics\":\"kitty\",\"remote\":true,\"shm\":false,\"raw\":false,\"png\":true"));
    }
    {
        Capture cap;
        MediaCaps caps;
        const std::string ready = ready_json_for(plain_config(), cap, &caps);
        TEST_ASSERT_TRUE(!caps.graphics_kitty && !caps.remote && !caps.shm && !caps.raw && !caps.png);
        TEST_ASSERT_TRUE(contains(ready, "\"graphics\":\"none\",\"remote\":false,\"shm\":false,\"raw\":false,\"png\":false"));
    }
    {
        Capture cap;
        MediaHostConfig cfg = kitty_config();
        cfg.dumb_terminal = true;
        MediaCaps caps;
        const std::string ready = ready_json_for(cfg, cap, &caps);
        TEST_ASSERT_TRUE(contains(ready, "\"graphics\":\"none\""));
        TEST_ASSERT_TRUE(!caps.graphics_kitty && !caps.shm && !caps.raw && !caps.png);
        TEST_ASSERT_TRUE(contains(ready, "\"shm\":false,\"raw\":false,\"png\":false"));
        TEST_ASSERT_EQUAL_INT(0, cap.count("media/activity"));
    }
    {
        Capture cap;
        MediaHostConfig cfg = kitty_config();
        cfg.tmux = true;
        MediaCaps caps;
        const std::string ready = ready_json_for(cfg, cap, &caps);
        TEST_ASSERT_TRUE(contains(ready, "\"graphics\":\"none\""));
        // TMUX implies remote even when the caller did not set it.
        TEST_ASSERT_TRUE(caps.remote);
        TEST_ASSERT_TRUE(contains(ready, "\"remote\":true"));
        TEST_ASSERT_TRUE(!caps.graphics_kitty && !caps.shm && !caps.raw && !caps.png);
        TEST_ASSERT_TRUE(contains(ready, "\"shm\":false,\"raw\":false,\"png\":false"));
    }
}

static void test_no_probe_query_when_graphics_are_unavailable(void) {
    Capture cap;
    FrameHost host(plain_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    pump_once(host, 0, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::None, (int)host.probe_state());
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
}

static void test_probe_deadline_single_probe_and_cached_result(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);

    pump_once(host, 0, geo);
    TEST_ASSERT_EQUAL_STRING(probe_query().c_str(), plan_once(host, geo).c_str());
    pump_once(host, 199, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::Pending, (int)host.probe_state());
    TEST_ASSERT_EQUAL_INT(0, (int)cap.notes.size());
    pump_once(host, 200, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::None, (int)host.probe_state());
    TEST_ASSERT_EQUAL_INT(2, (int)cap.notes.size());
    TEST_ASSERT_TRUE(contains(cap.notes[0].second, "\"method\":\"media/theme\""));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"method\":\"media/ready\""));
    TEST_ASSERT_TRUE(contains(cap.notes[1].second, "\"graphics\":\"none\""));
    pump_once(host, 250, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/ready"));

    // Cached result: a second view is ready in the same pump, no new theme, no new probe.
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "Chart 2", 20, 10));
    geo.add(host.view_tag("v2"), {0, 20, 20, 10}, {0, 0, 80, 24});
    pump_once(host, 250, geo);
    TEST_ASSERT_EQUAL_INT(2, cap.count("media/ready"));
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/theme"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"view\":\"v2\""));

    // Exactly one probe per process: closing and reopening views never queries again.
    host.close_view("v1");
    host.close_view("v2");
    plan_once(host, geo);
    TEST_ASSERT_TRUE(host.open_view("plug", "v3", "Chart 3", 20, 10));
    geo.clear();
    geo.add(host.view_tag("v3"), {0, 0, 20, 10}, {0, 0, 80, 24});
    pump_once(host, 300, geo);
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_INT(3, cap.count("media/ready"));
}

static void test_dormant_without_a_media_block(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    pump_once(host, 0, geo);
    TEST_ASSERT_EQUAL_INT((int)ProbeState::NotStarted, (int)host.probe_state());
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_INT(0, (int)cap.notes.size());
}

static void test_delete_before_retransmit(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    const std::string first = transmit_png(1000, "AAAA") + "\x1b[1;1H" + place(1000, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING(first.c_str(), plan_once(host, geo).c_str());
    host.take_acks();

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400, "BBBB"), 40, 20));
    const std::string second = delete_image(1000) + transmit_png(1000, "BBBB") + "\x1b[1;1H" +
                               place(1000, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING(second.c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_FALSE(second.find("f=24") != std::string::npos);
    TEST_ASSERT_FALSE(second.find("f=32") != std::string::npos);
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 2 && acks[0].shown && acks[0].credit);
    TEST_ASSERT_EQUAL_STRING("BBBB", host.find_view("v1")->placed.base64.c_str());
}

static void test_png_frame_round_trip(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 3, "Zm9v", 400, 400, 40, 20));
    TEST_ASSERT_EQUAL_STRING((transmit_png(1000, "Zm9v") + "\x1b[1;1H" + place(1000, 1, 40, 20)).c_str(),
                             plan_once(host, geo).c_str());
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 3 && acks[0].shown && acks[0].credit);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedBadFormat,
                          (int)host.ingest_png_frame("v1", 4, "not base64!", 400, 400, 40, 20));
}

static void test_partial_clip_trims_placement_and_source_rect(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    geo.add(host.view_tag("v1"), {2, 5, 40, 20}, {2, 5, 40, 10});
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400), 40, 20));
    const std::string out = plan_once(host, geo);
    const std::string suffix = "\x1b[6;3H" + place(1000, 1, 40, 10, 0, 0, 400, 200);
    TEST_ASSERT_EQUAL_INT(0, (int)out.compare(out.size() - suffix.size(), suffix.size(), suffix));
    const MediaPlacement& p = host.find_view("v1")->placement;
    TEST_ASSERT_TRUE(p.valid);
    TEST_ASSERT_EQUAL_INT(2, p.cell_x);
    TEST_ASSERT_EQUAL_INT(5, p.cell_y);
    TEST_ASSERT_EQUAL_INT(40, p.cols);
    TEST_ASSERT_EQUAL_INT(10, p.rows);
    TEST_ASSERT_EQUAL_INT(0, p.sx);
    TEST_ASSERT_EQUAL_INT(0, p.sy);
    TEST_ASSERT_EQUAL_INT(400, p.sw);
    TEST_ASSERT_EQUAL_INT(200, p.sh);
}

static void test_re_place_on_repaint_region(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    host.mark_repaint({10, 2, 4, 4});  // inside the block's rect
    TEST_ASSERT_EQUAL_STRING(("\x1b[1;1H" + place(1000, 1, 40, 20)).c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    host.mark_repaint({70, 2, 4, 4});  // outside
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
}

static void test_four_view_cap_and_bad_view_id(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "T", 10, 5));
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "T", 10, 5));
    TEST_ASSERT_TRUE(host.open_view("plug", "v3", "T", 10, 5));
    TEST_ASSERT_TRUE(host.open_view("plug", "v4", "T", 10, 5));
    TEST_ASSERT_EQUAL_INT(4, (int)host.view_count());
    TEST_ASSERT_FALSE(host.open_view("plug", "v5", "T", 10, 5));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"method\":\"media/close\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"params\":{\"view\":\"v5\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"view\":\"v5\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"reason\":\"too many views\""));

    host.close_view("v1");
    TEST_ASSERT_TRUE(host.open_view("plug", "v5", "T", 10, 5));
    TEST_ASSERT_EQUAL_INT(4, (int)host.view_count());

    TEST_ASSERT_FALSE(host.open_view("plug", "v5", "T", 10, 5));  // duplicate
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"params\":{\"view\":\"v5\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"reason\":\"duplicate view\""));

    TEST_ASSERT_FALSE(host.open_view("plug", "bad id", "T", 10, 5));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"params\":{\"view\":\"bad id\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"reason\":\"bad view id\""));
}

/* Focusing a view reports every view whose focus moved: the ones it unfocused
 * first, then the hit, which is reported even when it already held the focus. */
static void test_focus_view_by_tag_reports_every_change(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "T", 10, 5));
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "T", 10, 5));
    const void* t1 = host.view_tag("v1");
    const void* t2 = host.view_tag("v2");
    TEST_ASSERT_NOT_NULL(t1);
    TEST_ASSERT_NOT_NULL(t2);

    std::vector<std::string> changed = host.focus_view_by_tag(t1);
    TEST_ASSERT_EQUAL(1, (int)changed.size());
    TEST_ASSERT_EQUAL_STRING("v1", changed[0].c_str());
    TEST_ASSERT_TRUE(host.find_view("v1")->focused);
    TEST_ASSERT_FALSE(host.find_view("v2")->focused);

    changed = host.focus_view_by_tag(t2);
    TEST_ASSERT_EQUAL(2, (int)changed.size());
    TEST_ASSERT_EQUAL_STRING("v1", changed[0].c_str());
    TEST_ASSERT_EQUAL_STRING("v2", changed[1].c_str());
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
    TEST_ASSERT_TRUE(host.find_view("v2")->focused);

    changed = host.focus_view_by_tag(t2);
    TEST_ASSERT_EQUAL(1, (int)changed.size());
    TEST_ASSERT_EQUAL_STRING("v2", changed[0].c_str());

    TEST_ASSERT_TRUE(host.focus_view_by_tag(nullptr).empty());
    TEST_ASSERT_TRUE(host.focus_view_by_tag((const void*)&cap).empty());
}

static void test_held_bytes_budget_evicts_oldest_placed_buffer(void) {
    Capture cap;
    const size_t frame_bytes = 1024u * 1024u;
    const std::string payload(frame_bytes, 'A');
    FrameHost host(kitty_config(), {capture_notify, &cap}, 3 * frame_bytes);
    MediaGeometrySet geo;
    for (const char* id : {"v1", "v2", "v3", "v4"}) {
        TEST_ASSERT_TRUE(host.open_view("plug", id, "Big", 40, 20));
        geo.add(host.view_tag(id), {0, 0, 40, 20}, {0, 0, 80, 24});
    }
    pump_once(host, 0, geo);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    pump_once(host, 0, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)frame_bytes, (int)host.held_bytes());
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)(2 * frame_bytes), (int)host.held_bytes());
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_FALSE(host.find_view("v2")->placed.empty());

    // A third placed buffer exactly fills the budget; nothing is evicted.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v3", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)(3 * frame_bytes), (int)host.held_bytes());
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_FALSE(host.find_view("v3")->placed.empty());

    // A fourth would exceed the budget: the oldest placed buffer (v1) is evicted.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v4", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    TEST_ASSERT_TRUE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_FALSE(host.find_view("v2")->placed.empty());
    TEST_ASSERT_TRUE(host.find_view("v4")->has_pending);
    TEST_ASSERT_EQUAL_INT((int)(3 * frame_bytes), (int)host.held_bytes());
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)(3 * frame_bytes), (int)host.held_bytes());
    TEST_ASSERT_TRUE(host.find_view("v1")->placed.empty());

    // Hiding and showing the evicted view asks the plugin to republish.
    geo.clear();
    pump_once(host, 10, geo);
    plan_once(host, geo);
    host.take_acks();
    geo.add(host.view_tag("v1"), {0, 0, 40, 20}, {0, 0, 80, 24});
    pump_once(host, 20, geo);
    plan_once(host, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/refresh"));
}

static void test_budget_replacing_pending_keeps_placed_and_fits(void) {
    Capture cap;
    const size_t frame_bytes = 1024u * 1024u;
    const std::string payload(frame_bytes, 'A');
    FrameHost host(kitty_config(), {capture_notify, &cap}, 2 * frame_bytes);
    MediaGeometrySet geo;
    for (const char* id : {"v1", "v2"}) {
        TEST_ASSERT_TRUE(host.open_view("plug", id, "Big", 40, 20));
        geo.add(host.view_tag(id), {0, 0, 40, 20}, {0, 0, 80, 24});
    }
    pump_once(host, 0, geo);
    host.on_apc(ApcEvent{"Gi=31;OK"});
    pump_once(host, 0, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)frame_bytes, (int)host.held_bytes());

    // v2 holds a pending frame and receives another: the replaced pending slot
    // is not counted against the budget, so v1's placed buffer is not evicted
    // (1M placed + 1M pending = 2M, at the 2M budget; counting the replaced
    // pending byte-for-byte would have evicted v1).
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 2, png_buffer(400, 400, payload.c_str()), 40, 20));
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_TRUE(host.find_view("v2")->has_pending);
    TEST_ASSERT_EQUAL_INT(2, (int)host.find_view("v2")->pending_frame);
    TEST_ASSERT_EQUAL_INT((int)(2 * frame_bytes), (int)host.held_bytes());
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 1 && !acks[0].shown && acks[0].credit);
}

/* The default cap is reachable by production frames: four views holding one
 * max-size (4 MiB) PNG frame each fill it, so the next max-size frame evicts
 * the oldest placed buffer. */
static void test_default_budget_binds_at_a_max_size_frame(void) {
    Capture cap;
    const size_t frame_bytes = 4u * 1024u * 1024u;  // the PNG base64 ceiling
    TEST_ASSERT_EQUAL_INT((int)(4 * frame_bytes), (int)FrameHost::kMaxHeldBytes);
    const std::string payload(frame_bytes, 'A');
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    for (const char* id : {"v1", "v2", "v3", "v4"}) {
        TEST_ASSERT_TRUE(host.open_view("plug", id, "Big", 40, 20));
        geo.add(host.view_tag(id), {0, 0, 40, 20}, {0, 0, 80, 24});
    }
    resolve_kitty(host, geo);
    for (const char* id : {"v1", "v2", "v3", "v4"}) {
        TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                              (int)host.ingest_image(id, 1, png_buffer(400, 400, payload.c_str()), 40, 20));
        plan_once(host, geo);
        host.take_acks();
    }
    TEST_ASSERT_EQUAL_INT((int)FrameHost::kMaxHeldBytes, (int)host.held_bytes());
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());

    // A second max-size frame for the oldest view (v1) would make five frames,
    // so v1's own placed buffer is the one evicted.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400, payload.c_str()), 40, 20));
    TEST_ASSERT_TRUE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_FALSE(host.find_view("v2")->placed.empty());
    TEST_ASSERT_EQUAL_INT((int)FrameHost::kMaxHeldBytes, (int)host.held_bytes());
}

static void test_title_is_cut_on_a_utf8_boundary(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});

    // 119 ASCII bytes then a 2-byte character: only the 119 bytes fit.
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", std::string(119, 'a') + "\xc3\xa9tail", 10, 5));
    TEST_ASSERT_EQUAL_INT(119, (int)host.find_view("v1")->title.size());
    TEST_ASSERT_EQUAL_STRING(std::string(119, 'a').c_str(), host.find_view("v1")->title.c_str());

    // 118 ASCII bytes then the same character fits exactly in 120 bytes.
    const std::string exact = std::string(118, 'a') + "\xc3\xa9";
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", exact, 10, 5));
    TEST_ASSERT_EQUAL_INT(120, (int)host.find_view("v2")->title.size());
    TEST_ASSERT_EQUAL_STRING(exact.c_str(), host.find_view("v2")->title.c_str());

    // 119 ASCII bytes then a 3-byte character leaves no partial sequence.
    TEST_ASSERT_TRUE(host.open_view("plug", "v3", std::string(119, 'a') + "\xe2\x82\xacx", 10, 5));
    TEST_ASSERT_EQUAL_INT(119, (int)host.find_view("v3")->title.size());
}

static void test_frame_dims_mismatch_dropped_shown_false(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    // Expected 400x400; 400x300 is stale.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedDims,
                          (int)host.ingest_image("v1", 9, png_buffer(400, 300), 40, 20));
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 9);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/resize"));
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/refresh"));
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    // One pixel of tolerance is accepted.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 10, png_buffer(401, 400), 40, 20));
    TEST_ASSERT_TRUE(contains(plan_once(host, geo), "a=t,f=100,"));
    host.take_acks();
}

static void test_terminal_resize_emits_media_resize(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT(2, (int)cap.notes.size());

    pump_once(host, 60, geo, CellMetrics{100, 30, 1000, 600});  // same 10x20 px cells, bigger terminal
    TEST_ASSERT_EQUAL_INT(3, (int)cap.notes.size());
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"method\":\"media/resize\""));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"view\":\"v1\",\"cols\":40,\"rows\":20"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"pixels\":{\"cw\":10,\"ch\":20}"));
    // D1: media/resize carries the terminal geometry alongside the block budget.
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"pixels\":{\"cw\":10,\"ch\":20},\"terminal\":{\"cols\":100,\"rows\":30}"));

    pump_once(host, 70, geo, CellMetrics{100, 30, 2000, 900});  // cells become 20x30 px
    TEST_ASSERT_EQUAL_INT(4, (int)cap.notes.size());
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"pixels\":{\"cw\":20,\"ch\":30}"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"terminal\":{\"cols\":100,\"rows\":30}"));
}

/* PNG passthrough is the only transport: a frame with any other transport is
 * acked shown:false, credit:true, writes nothing and leaves the view open. */
static void test_rejected_non_png_transport_frame(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedTransport, (int)host.reject_frame_transport("v1", 5));
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 5);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());
    TEST_ASSERT_TRUE(host.find_view("v1") != nullptr);
    TEST_ASSERT_FALSE(host.find_view("v1")->has_pending);
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/close"));

    /* The view is still usable: a later PNG frame places normally. */
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 6, "Zm9v", 400, 400, 40, 20));
    const std::string out = plan_once(host, geo);
    TEST_ASSERT_TRUE(contains(out, transmit_png(1000, "Zm9v").c_str()));
    TEST_ASSERT_TRUE(out.find("f=24") == std::string::npos);
    TEST_ASSERT_TRUE(out.find("f=32") == std::string::npos);
    const std::vector<MediaAck> later = host.take_acks();
    TEST_ASSERT_TRUE(later.size() == 1 && later[0].frame == 6 && later[0].shown && later[0].credit);

    /* A frame for an unknown view is ignored. */
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::NoView, (int)host.reject_frame_transport("v9", 7));
    TEST_ASSERT_EQUAL_INT(0, (int)host.take_acks().size());
}

static void test_media_theme_from_uses_theme_scheme_and_background(void) {
    const MediaTheme dark = media_theme_from(theme_default());
    TEST_ASSERT_EQUAL_STRING("dark", dark.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("", dark.background.c_str());
    TEST_ASSERT_TRUE(dark.motion);
    Theme light = theme_default();
    light.scheme = "light";
    light.background = "#f0f0f0";
    const MediaTheme sent = media_theme_from(light);
    TEST_ASSERT_EQUAL_STRING("light", sent.scheme.c_str());
    TEST_ASSERT_EQUAL_STRING("#f0f0f0", sent.background.c_str());
    TEST_ASSERT_TRUE(sent.motion);
    light.scheme.clear();
    TEST_ASSERT_EQUAL_STRING("dark", media_theme_from(light).scheme.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_lifecycle_probe_gating_and_ack_timing);
    RUN_TEST(test_hidden_view_frame_is_dropped_without_placement);
    RUN_TEST(test_superseded_pending_frame_acked_false_true);
    RUN_TEST(test_close_with_pending_acks_false_false_and_deletes);
    RUN_TEST(test_caps_decision_table);
    RUN_TEST(test_no_probe_query_when_graphics_are_unavailable);
    RUN_TEST(test_probe_deadline_single_probe_and_cached_result);
    RUN_TEST(test_dormant_without_a_media_block);
    RUN_TEST(test_delete_before_retransmit);
    RUN_TEST(test_png_frame_round_trip);
    RUN_TEST(test_partial_clip_trims_placement_and_source_rect);
    RUN_TEST(test_re_place_on_repaint_region);
    RUN_TEST(test_four_view_cap_and_bad_view_id);
    RUN_TEST(test_focus_view_by_tag_reports_every_change);
    RUN_TEST(test_held_bytes_budget_evicts_oldest_placed_buffer);
    RUN_TEST(test_budget_replacing_pending_keeps_placed_and_fits);
    RUN_TEST(test_default_budget_binds_at_a_max_size_frame);
    RUN_TEST(test_title_is_cut_on_a_utf8_boundary);
    RUN_TEST(test_frame_dims_mismatch_dropped_shown_false);
    RUN_TEST(test_terminal_resize_emits_media_resize);
    RUN_TEST(test_rejected_non_png_transport_frame);
    RUN_TEST(test_media_theme_from_uses_theme_scheme_and_background);
    return UNITY_END();
}
