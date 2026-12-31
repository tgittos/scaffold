#include "unity.h"
#include "ui/tui/media/frame_host.hpp"
#include "ui/tui/media/kitty_graphics.hpp"

#include <cstdlib>
#include <map>
#include <set>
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

static int count_view(const Capture& cap, const char* method, const char* view) {
    const std::string needle = std::string("\"method\":\"") + method + "\"";
    const std::string view_needle = std::string("\"view\":\"") + view + "\"";
    int n = 0;
    for (const auto& note : cap.notes) {
        if (note.second.find(needle) != std::string::npos &&
            note.second.find(view_needle) != std::string::npos)
            n++;
    }
    return n;
}

/* --- A scanner for the planner's frame output: the APC graphics commands it
 * wrote with the CUP cursor each arrived after, plus the largest base64
 * chunk. --- */

struct ScannedPlace {
    int image = 0, pid = -1, row = 0, col = 0;
    int c = 0, r = 0, x = 0, y = 0, w = 0, h = 0;
    bool operator==(const ScannedPlace&) const = default;
};

struct ScannedFrame {
    std::vector<int> deleted;      // d=I image ids, in emission order
    std::vector<int> transmitted;  // a=t image ids
    std::vector<ScannedPlace> placements;
    size_t max_chunk = 0;
    int non_png_transmits = 0;  // any a=t whose f is not 100
};

static std::string control_value(const std::string& control, const char* key) {
    size_t start = 0;
    while (start <= control.size()) {
        const size_t comma = control.find(',', start);
        const std::string part = control.substr(start, comma == std::string::npos ? comma : comma - start);
        const size_t eq = part.find('=');
        if (eq != std::string::npos && part.substr(0, eq) == key) return part.substr(eq + 1);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return {};
}

static int control_int(const std::string& control, const char* key, int fallback = 0) {
    const std::string v = control_value(control, key);
    return v.empty() ? fallback : atoi(v.c_str());
}

static ScannedFrame scan_plan(const std::string& out) {
    ScannedFrame f;
    int cursor_row = 0, cursor_col = 0;
    for (size_t i = 0; i < out.size(); i++) {
        if (out[i] != '\x1b' || i + 1 >= out.size()) continue;
        if (out[i + 1] == '[') {
            size_t j = i + 2;
            int a = 0, b = 0;
            while (j < out.size() && out[j] >= '0' && out[j] <= '9') { a = a * 10 + (out[j] - '0'); j++; }
            if (j < out.size() && out[j] == ';') {
                j++;
                while (j < out.size() && out[j] >= '0' && out[j] <= '9') { b = b * 10 + (out[j] - '0'); j++; }
                if (j < out.size() && out[j] == 'H') {
                    cursor_row = a;
                    cursor_col = b;
                    i = j;
                }
            }
            continue;
        }
        if (out[i + 1] != '_' || i + 2 >= out.size() || out[i + 2] != 'G') continue;
        const size_t end = out.find("\x1b\\", i + 3);
        if (end == std::string::npos) break;
        const std::string body = out.substr(i + 3, end - (i + 3));
        const size_t semi = body.find(';');
        const std::string control = body.substr(0, semi);
        const size_t payload = semi == std::string::npos ? 0 : body.size() - semi - 1;
        if (payload > f.max_chunk) f.max_chunk = payload;
        const std::string action = control_value(control, "a");
        if (action == "d") {
            if (control_value(control, "d") == "I") f.deleted.push_back(control_int(control, "i"));
        } else if (action == "t") {
            if (control_int(control, "f") != 100) f.non_png_transmits++;
            f.transmitted.push_back(control_int(control, "i"));
        } else if (action == "p") {
            ScannedPlace p;
            p.image = control_int(control, "i");
            p.pid = control_int(control, "p", -1);
            p.row = cursor_row;
            p.col = cursor_col;
            p.c = control_int(control, "c");
            p.r = control_int(control, "r");
            p.x = control_int(control, "x");
            p.y = control_int(control, "y");
            p.w = control_int(control, "w");
            p.h = control_int(control, "h");
            f.placements.push_back(p);
        }
        i = end + 1;
    }
    return f;
}

/* What the terminal holds after a sequence of frames: the image ids present,
 * each image's one placement (kitty replaces a placement with the same image
 * and placement id), and a count of every invariant it saw broken: a
 * placement before its image was transmitted, a retransmit without a delete
 * first, a placement id other than 1, two placements for one image in one
 * frame, or an unchanged placement emitted again. */
struct TerminalModel {
    std::set<int> present;
    std::map<int, ScannedPlace> placed;
    int violations = 0;

    void apply(const ScannedFrame& f) {
        for (int id : f.deleted) {
            present.erase(id);
            placed.erase(id);
        }
        for (int id : f.transmitted) {
            if (present.count(id)) violations++;
            present.insert(id);
            placed.erase(id);
        }
        std::set<int> placed_now;
        for (const ScannedPlace& p : f.placements) {
            if (!present.count(p.image)) violations++;
            if (p.pid != 1) violations++;
            if (!placed_now.insert(p.image).second) violations++;
            auto it = placed.find(p.image);
            if (it != placed.end() && it->second == p) violations++;
            placed[p.image] = p;
        }
    }
};

/* The placement the planner must emit for a block: its visible rect
 * (`abs` ∩ `clip`) as the cell position and c/r, the pixel source rect only
 * when clipped. */
static ScannedPlace expected_place(int image, Rect abs, Rect clip, int cw, int ch) {
    const Rect vis = abs.intersect(clip);
    ScannedPlace p;
    p.image = image;
    p.pid = 1;
    p.row = vis.y + 1;
    p.col = vis.x + 1;
    p.c = vis.w;
    p.r = vis.h;
    if (vis.x > abs.x || vis.y > abs.y || vis.w < abs.w || vis.h < abs.h) {
        p.x = (vis.x - abs.x) * cw;
        p.y = (vis.y - abs.y) * ch;
        p.w = vis.w * cw;
        p.h = vis.h * ch;
    }
    return p;
}

static const std::string* find_note(const Capture& cap, const char* fragment) {
    for (const auto& note : cap.notes) {
        if (note.second.find(fragment) != std::string::npos) return &note.second;
    }
    return nullptr;
}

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
    TEST_ASSERT_FALSE(view->instances[0]->placement.valid);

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

    /* No block yet: the view opens visible and stays that way, so tg renders
     * it at the visible rate for a snapshot taken before the reply embeds it;
     * no media/activity line is sent. */
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/activity"));
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/ready"));

    /* A frame for a view with no block is dropped, its credit withheld. */
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedHidden,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400), 40, 20));
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL_INT(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 1);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_FALSE(acks[0].credit);
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    /* The block appears: the withheld credit is granted back and a republish
     * is asked for the frame that was dropped, with no activity line (the
     * view never stopped being visible). */
    show_view(host, geo);
    pump_once(host, 90, geo);
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/activity"));
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/credit"));
    TEST_ASSERT_TRUE(contains(*cap.find("media/credit"),
                              "{\"jsonrpc\":\"2.0\",\"method\":\"media/credit\",\"params\":{\"view\":\"v1\"}}"));
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/refresh"));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400), 40, 20));
    TEST_ASSERT_TRUE(contains(plan_once(host, geo), "\x1b_Ga=p,"));
    acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 2 && acks[0].shown && acks[0].credit);

    /* Scrolled out of the viewport: now hidden, the image deleted, frames
     * dropped again. */
    geo.clear();
    pump_once(host, 100, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(*cap.find("media/activity"), "\"activity\":\"hidden\""));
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
    const MediaPlacement& p = host.find_view("v1")->instances[0]->placement;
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

/* Activity is driven by the painter's geometry and focus, edge-triggered: the
 * view opens as visible (tg's default), focus outranks visibility, a view
 * with less than half its rows in the viewport is background, and a focused
 * view scrolled out of the viewport loses the focus and goes hidden. */
static void test_activity_transitions_follow_geometry_and_focus(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    // Opened visible: tg already defaults new views to visible, so nothing is sent.
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/activity"));
    pump_once(host, 20, geo);
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/activity"));

    host.set_focused("v1", true);
    pump_once(host, 30, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/activity"));
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"v1\",\"activity\":\"focused\"}}",
        cap.notes.back().second.c_str());
    pump_once(host, 40, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/activity"));

    // 5 of 20 rows inside the clip: a sliver, so the producer slows to background.
    host.set_focused("v1", false);
    geo.clear();
    geo.add(host.view_tag("v1"), {0, 0, 40, 20}, {0, 0, 80, 5});
    pump_once(host, 50, geo);
    TEST_ASSERT_EQUAL_INT(2, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"background\""));

    // Half the rows visible counts as mostly visible.
    geo.clear();
    geo.add(host.view_tag("v1"), {0, 0, 40, 20}, {0, 0, 80, 10});
    pump_once(host, 60, geo);
    TEST_ASSERT_EQUAL_INT(3, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"visible\""));

    // A focused view scrolled out of view: unfocused and hidden in one pump.
    host.set_focused("v1", true);
    pump_once(host, 70, geo);
    TEST_ASSERT_EQUAL_INT(4, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"focused\""));
    geo.clear();
    pump_once(host, 80, geo);
    TEST_ASSERT_EQUAL_INT(5, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"hidden\""));
    TEST_ASSERT_FALSE(host.find_view("v1")->focused);
    std::vector<std::string> unfocused = host.take_unfocused();
    TEST_ASSERT_EQUAL_INT(1, (int)unfocused.size());
    TEST_ASSERT_EQUAL_STRING("v1", unfocused[0].c_str());
    TEST_ASSERT_TRUE(host.take_unfocused().empty());
    pump_once(host, 90, geo);
    TEST_ASSERT_EQUAL_INT(5, cap.count("media/activity"));

    // Scrolled back into view: visible again (no refresh; it never showed a frame).
    show_view(host, geo);
    pump_once(host, 100, geo);
    TEST_ASSERT_EQUAL_INT(6, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"visible\""));
    TEST_ASSERT_EQUAL_INT(0, cap.count("media/refresh"));
}

/* A view that goes hidden and comes back: the hidden frame is dropped
 * shown:false, credit:false (credit withheld), and on resume the planner sends
 * media/credit and media/refresh (tg resets `shown`, so the previous frame
 * number is republished) and re-places the frame it still holds. */
static void test_hidden_view_resumes_with_credit_refresh_and_last_frame(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    TEST_ASSERT_EQUAL_STRING((transmit_png(1000, "AAAA") + "\x1b[1;1H" + place(1000, 1, 40, 20)).c_str(),
                             plan_once(host, geo).c_str());
    std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 1 && acks[0].shown && acks[0].credit);
    TEST_ASSERT_TRUE(host.find_view("v1")->has_shown);
    // Scrolled out of the viewport: hidden, the image deleted.
    geo.clear();
    pump_once(host, 100, geo);
    TEST_ASSERT_EQUAL_INT(1, cap.count("media/activity"));
    TEST_ASSERT_TRUE(contains(cap.notes.back().second, "\"activity\":\"hidden\""));
    TEST_ASSERT_EQUAL_STRING(delete_image(1000).c_str(), plan_once(host, geo).c_str());
    TEST_ASSERT_FALSE(host.find_view("v1")->image_present);

    // A frame while hidden: dropped shown:false, credit:false, credit withheld.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::DroppedHidden,
                          (int)host.ingest_image("v1", 2, png_buffer(400, 400, "BBBB"), 40, 20));
    acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 2 && !acks[0].shown && !acks[0].credit);
    TEST_ASSERT_TRUE(host.find_view("v1")->credit_withheld);

    // Visible again: activity, then credit, then refresh; the last frame is
    // retransmitted (after a delete) and re-placed exactly where it was.
    show_view(host, geo);
    const size_t resume_before = cap.notes.size();
    pump_once(host, 200, geo);
    TEST_ASSERT_EQUAL_INT(resume_before + 3, (int)cap.notes.size());
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"v1\",\"activity\":\"visible\"}}",
        cap.notes[resume_before].second.c_str());
    TEST_ASSERT_EQUAL_STRING("{\"jsonrpc\":\"2.0\",\"method\":\"media/credit\",\"params\":{\"view\":\"v1\"}}",
                             cap.notes[resume_before + 1].second.c_str());
    TEST_ASSERT_EQUAL_STRING("{\"jsonrpc\":\"2.0\",\"method\":\"media/refresh\",\"params\":{\"view\":\"v1\"}}",
                             cap.notes[resume_before + 2].second.c_str());
    TEST_ASSERT_FALSE(host.find_view("v1")->credit_withheld);
    const std::string resumed = delete_image(1000) + transmit_png(1000, "AAAA") + "\x1b[1;1H" + place(1000, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING(resumed.c_str(), plan_once(host, geo).c_str());
    pump_once(host, 210, geo);
    TEST_ASSERT_EQUAL_INT(resume_before + 3, (int)cap.notes.size());  // edge-triggered: nothing more

    // The republished frame (same number, tg reset `shown`) is a new generation.
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    TEST_ASSERT_EQUAL_STRING((delete_image(1000) + transmit_png(1000, "AAAA") + "\x1b[1;1H" +
                              place(1000, 1, 40, 20)).c_str(),
                             plan_once(host, geo).c_str());
    acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 1 && acks[0].shown && acks[0].credit);
}

/* A cell-metric or terminal-size change is one media/resize per ready view per
 * frame boundary, emitted after media/activity, and it reaches the plugin
 * before any placement written for that frame (the placement then uses the
 * new pixel geometry). */
static void test_resize_follows_activity_and_precedes_placements(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    const size_t notes_before = cap.notes.size();

    // Hidden and resized in the same pump: activity hidden comes before resize.
    geo.clear();
    pump_once(host, 60, geo, CellMetrics{100, 30, 1000, 600});
    TEST_ASSERT_EQUAL_INT(notes_before + 2, cap.notes.size());
    TEST_ASSERT_TRUE(contains(cap.notes[notes_before].second, "\"method\":\"media/activity\""));
    TEST_ASSERT_TRUE(contains(cap.notes[notes_before].second, "\"activity\":\"hidden\""));
    TEST_ASSERT_EQUAL_STRING(
        "{\"jsonrpc\":\"2.0\",\"method\":\"media/resize\",\"params\":{\"view\":\"v1\",\"cols\":40,\"rows\":20,"
        "\"pixels\":{\"cw\":10,\"ch\":20},\"terminal\":{\"cols\":100,\"rows\":30}}}",
        cap.notes[notes_before + 1].second.c_str());
    TEST_ASSERT_EQUAL_STRING(delete_image(1000).c_str(), plan_once(host, geo).c_str());
    pump_once(host, 70, geo, CellMetrics{100, 30, 1000, 600});
    TEST_ASSERT_EQUAL_INT(notes_before + 2, cap.notes.size());  // once per change

    // Visible, clipped to 10 rows and with 20x30 px cells: the one resize goes
    // out before the plan that writes the placement, which carries the source
    // rect in the new pixel geometry (10 * 30 = 300 px tall).
    geo.clear();
    geo.add(host.view_tag("v1"), {0, 0, 40, 20}, {0, 0, 80, 10});
    const size_t visible_before = cap.notes.size();
    pump_once(host, 80, geo, CellMetrics{100, 30, 2000, 900});
    // activity (resumed), then refresh (it had shown a frame), then resize.
    TEST_ASSERT_EQUAL_INT(visible_before + 3, (int)cap.notes.size());
    TEST_ASSERT_TRUE(contains(cap.notes[visible_before].second, "\"activity\":\"visible\""));
    TEST_ASSERT_EQUAL_STRING("{\"jsonrpc\":\"2.0\",\"method\":\"media/refresh\",\"params\":{\"view\":\"v1\"}}",
                             cap.notes[visible_before + 1].second.c_str());
    TEST_ASSERT_TRUE(contains(cap.notes[visible_before + 2].second, "\"method\":\"media/resize\""));
    TEST_ASSERT_TRUE(contains(cap.notes[visible_before + 2].second, "\"pixels\":{\"cw\":20,\"ch\":30}"));
    TEST_ASSERT_TRUE(contains(cap.notes[visible_before + 2].second, "\"terminal\":{\"cols\":100,\"rows\":30}"));
    const std::string out = plan_once(host, geo);
    const ScannedFrame f = scan_plan(out);
    TEST_ASSERT_EQUAL_INT(1, (int)f.placements.size());
    ScannedPlace want;
    want.image = 1000;
    want.pid = 1;
    want.row = 1;
    want.col = 1;
    want.c = 40;
    want.r = 10;
    want.x = 0;
    want.y = 0;
    want.w = 400;
    want.h = 300;
    TEST_ASSERT_TRUE(f.placements[0] == want);
}

/* PNG passthrough validation (bad base64, oversize), chunked emission at
 * most 4096 base64 characters per APC, and no non-PNG (raw) transmit ever. */
static void test_png_validation_chunks_and_no_raw_escape(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);

    const std::string oversize(4u * 1024u * 1024u + 4u, 'A');
    const std::vector<std::string> bad_inputs = {"not base64!", "AAA", "A===", "AA=A", oversize, "AA\nA"};
    for (const std::string& bad : bad_inputs) {
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)FrameIngestResult::DroppedBadFormat,
                                      (int)host.ingest_png_frame("v1", 9, bad, 400, 400, 40, 20),
                                      bad.substr(0, 16).c_str());
        const std::vector<MediaAck> acks = host.take_acks();
        TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].frame == 9 && !acks[0].shown && !acks[0].credit);
    }
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    // A payload needing three chunks: 4096, 4096, 1808 characters.
    const std::string payload(10000, 'A');
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_png_frame("v1", 1, payload, 400, 400, 40, 20));
    const std::string out = plan_once(host, geo);
    const std::vector<std::string> chunks = chunk_base64(payload, 4096);
    TEST_ASSERT_EQUAL_INT(3, (int)chunks.size());
    std::string expected;
    for (size_t i = 0; i < chunks.size(); i++) {
        const bool more = i + 1 < chunks.size();
        expected += i == 0 ? ("\x1b_Ga=t,f=100,t=d,i=1000,q=2,m=" + std::string(more ? "1" : "0") + ";" + chunks[i] + "\x1b\\")
                           : ("\x1b_Gm=" + std::string(more ? "1" : "0") + ";" + chunks[i] + "\x1b\\");
    }
    expected += "\x1b[1;1H" + place(1000, 1, 40, 20);
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), out.c_str());
    const ScannedFrame f = scan_plan(out);
    TEST_ASSERT_EQUAL_UINT(4096, f.max_chunk);
    TEST_ASSERT_EQUAL_INT(0, f.non_png_transmits);
    TEST_ASSERT_TRUE(out.find("a=t,f=24") == std::string::npos);
    TEST_ASSERT_TRUE(out.find("a=t,f=32") == std::string::npos);
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_TRUE(acks.size() == 1 && acks[0].shown && acks[0].credit);
}

/* Scroll ghosting: two blocks in a 12-row viewport scrolled by one row at a
 * time to past both blocks and back. Every step's placement carries the new
 * cell row; a block clipped to nothing is deleted and not placed; a partially
 * visible one carries the reduced c/r and matching x/y/w/h; the terminal model
 * never sees a stacked, duplicated or changed-id placement; and scrolling back
 * restores the exact pre-scroll placements. */
static void test_scroll_steps_reclip_and_restore_placements(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "A", 40, 20));  // image id 1000, doc rows 0..19
    TEST_ASSERT_TRUE(host.open_view("plug", "v2", "B", 40, 10));  // image id 1001, doc rows 20..29
    const Rect clip{0, 0, 80, 12};
    auto build = [&](int scroll) {
        geo.clear();
        geo.add(host.view_tag("v1"), {0, -scroll, 40, 20}, clip);
        geo.add(host.view_tag("v2"), {0, 20 - scroll, 40, 10}, clip);
    };
    TerminalModel model;
    auto check = [&](int scroll) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, model.violations, "terminal placement invariant broken");
        const Rect r1 = Rect{0, -scroll, 40, 20}.intersect(clip);
        const Rect r2 = Rect{0, 20 - scroll, 40, 10}.intersect(clip);
        const bool v1_visible = r1.w > 0 && r1.h > 0;
        const bool v2_visible = r2.w > 0 && r2.h > 0;
        // A block clipped to nothing is deleted and has no placement.
        if (!v1_visible) TEST_ASSERT_TRUE_MESSAGE(model.placed.count(1000) == 0, "hidden v1 still placed");
        if (!v2_visible) TEST_ASSERT_TRUE_MESSAGE(model.placed.count(1001) == 0, "hidden v2 still placed");
        if (!v1_visible) TEST_ASSERT_TRUE_MESSAGE(model.present.count(1000) == 0, "hidden v1 image kept");
        if (v1_visible) {
            const ScannedPlace want = expected_place(1000, {0, -scroll, 40, 20}, clip, 10, 20);
            TEST_ASSERT_TRUE_MESSAGE(model.placed.at(1000) == want, "v1 placement off");
        }
        if (v2_visible) {
            const ScannedPlace want = expected_place(1001, {0, 20 - scroll, 40, 10}, clip, 10, 20);
            TEST_ASSERT_TRUE_MESSAGE(model.placed.at(1001) == want, "v2 placement off");
        }
    };
    auto step = [&](int scroll) {
        build(scroll);
        pump_once(host, (uint64_t)(1000 + scroll), geo);
        model.apply(scan_plan(plan_once(host, geo)));
        check(scroll);
    };

    // At scroll 12 both blocks are in the 12-row viewport: the starting point.
    build(12);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 1, png_buffer(400, 200, "BBBB"), 40, 10));
    model.apply(scan_plan(plan_once(host, geo)));
    check(12);
    const std::map<int, ScannedPlace> initial = model.placed;
    TEST_ASSERT_EQUAL_INT(2, (int)initial.size());

    for (int s = 11; s >= 0; s--) step(s);  // v2 scrolls out of the bottom of the viewport
    for (int s = 1; s <= 30; s++) step(s);
    // Both blocks are gone at the bottom; v1 went at 20, v2 at 30.
    TEST_ASSERT_TRUE(model.placed.empty());
    for (int s = 29; s >= 12; s--) step(s);
    TEST_ASSERT_TRUE(model.placed == initial);
}

/* fps logging: frames transmitted per second per view through the transport's
 * debug sink (ui.cpp gates that on debug logging and routes it to the plugin
 * log module, so --log debug shows it). */
struct DebugSink {
    std::vector<std::pair<std::string, std::string>> notes;
    std::vector<std::string> lines;
    static void notify(void* ctx, const char*, const char* json) {
        static_cast<DebugSink*>(ctx)->notes.push_back({"plug", json});
    }
    static void debug(void* ctx, const char* message) { static_cast<DebugSink*>(ctx)->lines.push_back(message); }
};

static void test_debug_log_reports_fps(void) {
    DebugSink sink;
    FrameHost host(kitty_config(), MediaTransport{.notify = DebugSink::notify, .ctx = &sink, .debug_log = DebugSink::debug});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    pump_once(host, 1000, geo);  // opens the window at t=1000
    TEST_ASSERT_TRUE(sink.lines.empty());
    for (uint64_t f = 1; f <= 3; f++) {
        TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                              (int)host.ingest_image("v1", f, png_buffer(400, 400, "AAAA"), 40, 20));
        plan_once(host, geo);
        host.take_acks();
    }
    pump_once(host, 1500, geo);  // window still open: nothing logged yet
    TEST_ASSERT_TRUE(sink.lines.empty());
    pump_once(host, 2000, geo);  // one second of three transmitted frames
    TEST_ASSERT_EQUAL_INT(1, (int)sink.lines.size());
    TEST_ASSERT_TRUE(sink.lines[0].find("media view v1: 3 frames in 1000 ms (3.0 fps)") != std::string::npos);
    TEST_ASSERT_TRUE(sink.lines[0].find("activity visible") != std::string::npos);
    pump_once(host, 3000, geo);  // an idle second logs nothing
    TEST_ASSERT_EQUAL_INT(1, (int)sink.lines.size());
}

/* A re-entered alternate screen (resume after a suspend): the host writes the
 * kitty delete-all when the old screen held an image, asks each ready view's
 * plugin to republish (media/resize then media/refresh, never a second
 * media/ready), and the next plan() retransmits the frame from core's own
 * `placed` buffer and re-places it without waiting for a new frame. */
static void test_reenter_replays_placed_and_notifies(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    const ScannedFrame first = scan_plan(plan_once(host, geo));
    TEST_ASSERT_EQUAL_INT(1, (int)first.placements.size());
    TEST_ASSERT_TRUE(host.has_terminal_images());
    host.take_acks();

    const int ready_before = cap.count("media/ready");
    const int resize_before = cap.count("media/resize");
    const int refresh_before = cap.count("media/refresh");
    Writer w(TermStyleCaps{});
    host.reenter(w);
    TEST_ASSERT_EQUAL_STRING("\x1b_Ga=d,q=2,d=A\x1b\\", w.out().c_str());
    TEST_ASSERT_FALSE(host.has_terminal_images());
    /* The asks ride on the next pump(), after its resize check. */
    TEST_ASSERT_EQUAL_INT(resize_before, cap.count("media/resize"));
    TEST_ASSERT_EQUAL_INT(refresh_before, cap.count("media/refresh"));
    pump_once(host, 1000, geo);
    TEST_ASSERT_EQUAL_INT(ready_before, cap.count("media/ready"));  // D7: one ready per view
    TEST_ASSERT_EQUAL_INT(resize_before + 1, cap.count("media/resize"));
    TEST_ASSERT_EQUAL_INT(refresh_before + 1, cap.count("media/refresh"));
    TEST_ASSERT_TRUE(cap.notes[cap.notes.size() - 2].second.find("\"method\":\"media/resize\"") != std::string::npos);
    TEST_ASSERT_TRUE(cap.notes[cap.notes.size() - 1].second.find("\"method\":\"media/refresh\"") != std::string::npos);

    /* The replay frame: delete, retransmit from `placed`, re-place. */
    const ScannedFrame replay = scan_plan(plan_once(host, geo));
    TEST_ASSERT_EQUAL_INT(1, (int)replay.deleted.size());
    TEST_ASSERT_EQUAL_INT(1000, replay.deleted[0]);
    TEST_ASSERT_EQUAL_INT(1000, replay.transmitted[0]);
    TEST_ASSERT_EQUAL_INT(1, (int)replay.placements.size());
    TEST_ASSERT_TRUE((replay.placements[0] == expected_place(1000, {0, 0, 40, 20}, {0, 0, 80, 24}, 10, 20)));
    TEST_ASSERT_TRUE(host.has_terminal_images());
    host.take_acks();
    /* A second replay has nothing new to tell the plugin: the refresh owed was
     * already asked for and no new frame arrived, so plan() stays quiet. */
    TEST_ASSERT_EQUAL_STRING("", plan_once(host, geo).c_str());

    /* A host with no view writes no APC bytes and sends nothing on re-enter. */
    Capture quiet;
    FrameHost empty(kitty_config(), {capture_notify, &quiet});
    Writer none(TermStyleCaps{});
    empty.reenter(none);
    TEST_ASSERT_EQUAL_STRING("", none.out().c_str());
    TEST_ASSERT_TRUE(quiet.notes.empty());
}

/* A view whose `placed` buffer the held-bytes budget evicted has nothing to
 * retransmit on a resume: it gets media/resize + media/refresh and no
 * transmit or placement of its own (D16), while the other view still replays
 * from core's buffer. */
static void test_reenter_evicted_view_gets_refresh_only(void) {
    Capture cap;
    const size_t frame_bytes = 1024u * 1024u;
    const std::string payload(frame_bytes, 'A');
    FrameHost host(kitty_config(), {capture_notify, &cap}, frame_bytes);
    MediaGeometrySet geo;
    for (const char* id : {"v1", "v2"}) {
        TEST_ASSERT_TRUE(host.open_view("plug", id, "Big", 40, 20));
        geo.add(host.view_tag(id), {0, 0, 40, 20}, {0, 0, 80, 24});
    }
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_FALSE(host.find_view("v1")->placed.empty());

    /* v2's frame is over the cap, so v1's placed buffer is evicted. */
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_TRUE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_FALSE(host.find_view("v2")->placed.empty());

    const int resize_before = cap.count("media/resize");
    const int refresh_before = cap.count("media/refresh");
    Writer w(TermStyleCaps{});
    host.reenter(w);
    TEST_ASSERT_TRUE(contains(w.out(), "a=d,q=2,d=A"));
    pump_once(host, 1000, geo);
    TEST_ASSERT_EQUAL_INT(resize_before + 2, cap.count("media/resize"));
    TEST_ASSERT_EQUAL_INT(refresh_before + 2, cap.count("media/refresh"));

    const ScannedFrame replay = scan_plan(plan_once(host, geo));
    /* v1 (image 1000) is not retransmitted and gets no second refresh; v2
     * (image 1001) is retransmitted from its placed buffer and re-placed. */
    TEST_ASSERT_EQUAL_INT(1, (int)replay.deleted.size());
    TEST_ASSERT_EQUAL_INT(1001, replay.deleted[0]);
    TEST_ASSERT_EQUAL_INT(1, (int)replay.transmitted.size());
    TEST_ASSERT_EQUAL_INT(1001, replay.transmitted[0]);
    TEST_ASSERT_EQUAL_INT(1, (int)replay.placements.size());
    TEST_ASSERT_EQUAL_INT(1001, replay.placements[0].image);
    TEST_ASSERT_EQUAL_INT(refresh_before + 2, cap.count("media/refresh"));
}

/* A view hidden at the resume is not asked to republish: everything queued is
 * moot while off screen. When it scrolls back in, the resume asks again
 * (media/refresh) and, its `placed` buffer having been evicted by the budget,
 * the republished frame is retransmitted and re-placed. */
static void test_reenter_skips_hidden_view_until_it_scrolls_back(void) {
    Capture cap;
    const size_t frame_bytes = 1024u * 1024u;
    const std::string payload(frame_bytes, 'A');
    FrameHost host(kitty_config(), {capture_notify, &cap}, frame_bytes);
    MediaGeometrySet geo;
    for (const char* id : {"v1", "v2"}) {
        TEST_ASSERT_TRUE(host.open_view("plug", id, "Big", 40, 20));
        geo.add(host.view_tag(id), {0, 0, 40, 20}, {0, 0, 80, 24});
    }
    resolve_kitty(host, geo);
    /* v1 shows a frame; v2's frame evicts v1's placed buffer. */
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v2", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    TEST_ASSERT_TRUE(host.find_view("v1")->placed.empty());
    TEST_ASSERT_TRUE(host.find_view("v1")->has_shown);

    /* v1 scrolls out of the viewport, then the screen is re-entered (resume). */
    geo.clear();
    geo.add(host.view_tag("v2"), {0, 0, 40, 20}, {0, 0, 80, 24});
    pump_once(host, 100, geo);
    TEST_ASSERT_FALSE(host.find_view("v1")->visible);
    const int v1_resize_before = count_view(cap, "media/resize", "v1");
    const int v1_refresh_before = count_view(cap, "media/refresh", "v1");
    Writer w(TermStyleCaps{});
    host.reenter(w);
    pump_once(host, 110, geo);
    /* Off screen at the resume: no resize, no refresh, nothing owed. */
    TEST_ASSERT_EQUAL_INT(v1_resize_before, count_view(cap, "media/resize", "v1"));
    TEST_ASSERT_EQUAL_INT(v1_refresh_before, count_view(cap, "media/refresh", "v1"));
    TEST_ASSERT_FALSE(host.find_view("v1")->refresh_requested);

    /* Back in view: it is asked to republish, and the frame it sends is
     * retransmitted and re-placed even though `placed` was evicted. */
    geo.add(host.view_tag("v1"), {0, 0, 40, 20}, {0, 0, 80, 24});
    pump_once(host, 120, geo);
    TEST_ASSERT_EQUAL_INT(v1_refresh_before + 1, count_view(cap, "media/refresh", "v1"));
    TEST_ASSERT_TRUE(host.find_view("v1")->refresh_requested);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, payload.c_str()), 40, 20));
    const ScannedFrame replay = scan_plan(plan_once(host, geo));
    TEST_ASSERT_EQUAL_INT(1, (int)replay.transmitted.size());
    TEST_ASSERT_EQUAL_INT(1000, replay.transmitted[0]);
    TEST_ASSERT_EQUAL_INT(1, (int)replay.placements.size());
    TEST_ASSERT_EQUAL_INT(1000, replay.placements[0].image);
}

/* A terminal resized while the resume was pending: the replay's resize carries
 * the new geometry, one corrected resize rather than a stale one followed by
 * the corrected one, and the refresh follows it. */
static void test_reenter_after_resize_emits_one_fresh_resize(void) {
    Capture cap;
    FrameHost host(kitty_config(), {capture_notify, &cap});
    MediaGeometrySet geo;
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 40, 20));
    show_view(host, geo);
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(400, 400, "AAAA"), 40, 20));
    plan_once(host, geo);
    host.take_acks();
    const int resize_before = cap.count("media/resize");
    const int refresh_before = cap.count("media/refresh");

    Writer w(TermStyleCaps{});
    host.reenter(w);
    pump_once(host, 100, geo, CellMetrics{100, 30, 1000, 600});
    TEST_ASSERT_EQUAL_INT(resize_before + 1, cap.count("media/resize"));
    TEST_ASSERT_EQUAL_INT(refresh_before + 1, cap.count("media/refresh"));
    TEST_ASSERT_TRUE(contains(cap.notes[cap.notes.size() - 2].second, "\"method\":\"media/resize\""));
    TEST_ASSERT_TRUE(contains(cap.notes[cap.notes.size() - 2].second, "\"terminal\":{\"cols\":100,\"rows\":30}"));
    TEST_ASSERT_TRUE(contains(cap.notes[cap.notes.size() - 1].second, "\"method\":\"media/refresh\""));
}

/* The same view embedded twice: one image, two placements (p=1, p=2), each
 * tracked on its own. A block that leaves the screen takes only its own
 * placement down; the other keeps showing the image. */
static void test_one_view_in_two_blocks_places_twice(void) {
    auto has = [](const std::string& s, const std::string& needle) { return s.find(needle) != std::string::npos; };
    FrameHost host(MediaHostConfig{.terminal_graphics = true}, MediaTransport{});
    TEST_ASSERT_TRUE(host.open_view("plug", "v1", "Chart", 20, 6));
    const void* first = host.view_tag("v1");
    const void* second = host.block_tag("v1", 1);
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_TRUE(first != second);

    MediaGeometrySet geo;
    geo.add(first, {0, 0, 20, 6}, {0, 0, 80, 40});
    geo.add(second, {0, 10, 20, 6}, {0, 0, 80, 40});
    resolve_kitty(host, geo);
    TEST_ASSERT_EQUAL_INT((int)FrameIngestResult::Accepted,
                          (int)host.ingest_image("v1", 1, png_buffer(200, 120), 20, 6));
    const std::string out = plan_once(host, geo);
    TEST_ASSERT_TRUE(has(out, transmit_png(1000, "AAAA")));
    TEST_ASSERT_TRUE(has(out, "\x1b[1;1H" + place(1000, 1, 20, 6)));
    TEST_ASSERT_TRUE(has(out, "\x1b[11;1H" + place(1000, 2, 20, 6)));
    TEST_ASSERT_TRUE(host.find_view("v1")->instances[0]->placed);
    TEST_ASSERT_TRUE(host.find_view("v1")->instances[1]->placed);

    /* The second block scrolls off: its placement is deleted, the first stays
     * (the image is not retransmitted or deleted). */
    MediaGeometrySet only_first;
    only_first.add(first, {0, 0, 20, 6}, {0, 0, 80, 40});
    const std::string out2 = plan_once(host, only_first);
    TEST_ASSERT_TRUE(out2.find(delete_placement(1000, 2)) != std::string::npos);
    TEST_ASSERT_FALSE(out2.find(delete_image(1000)) != std::string::npos);
    TEST_ASSERT_FALSE(out2.find(place(1000, 2, 20, 6)) != std::string::npos);
    TEST_ASSERT_FALSE(out2.find(place(1000, 1, 20, 6)) != std::string::npos);
    TEST_ASSERT_TRUE(host.find_view("v1")->instances[0]->placed);
    TEST_ASSERT_FALSE(host.find_view("v1")->instances[1]->placed);
    /* Still visible through its first block. */
    TEST_ASSERT_TRUE(host.find_view("v1")->visible);

    /* Both off screen: the view is hidden and the image (and with it every
     * placement) is deleted. */
    MediaGeometrySet none;
    const std::string out3 = plan_once(host, none);
    TEST_ASSERT_TRUE(out3.find(delete_image(1000)) != std::string::npos);
    TEST_ASSERT_FALSE(host.find_view("v1")->visible);
    TEST_ASSERT_FALSE(host.find_view("v1")->instances[0]->placed);
    TEST_ASSERT_FALSE(host.find_view("v1")->instances[1]->placed);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_lifecycle_probe_gating_and_ack_timing);
    RUN_TEST(test_one_view_in_two_blocks_places_twice);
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
    RUN_TEST(test_activity_transitions_follow_geometry_and_focus);
    RUN_TEST(test_hidden_view_resumes_with_credit_refresh_and_last_frame);
    RUN_TEST(test_resize_follows_activity_and_precedes_placements);
    RUN_TEST(test_png_validation_chunks_and_no_raw_escape);
    RUN_TEST(test_scroll_steps_reclip_and_restore_placements);
    RUN_TEST(test_debug_log_reports_fps);
    RUN_TEST(test_reenter_replays_placed_and_notifies);
    RUN_TEST(test_reenter_evicted_view_gets_refresh_only);
    RUN_TEST(test_reenter_skips_hidden_view_until_it_scrolls_back);
    RUN_TEST(test_reenter_after_resize_emits_one_fresh_resize);
    return UNITY_END();
}
