#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../geometry.hpp"
#include "../input/events.hpp"
#include "../render/fullscreen_renderer.hpp"
#include "../render/writer.hpp"
#include "../style/theme.hpp"
#include "../term/backend.hpp"

namespace tui {

/* One frame's payload: the validated PNG base64 (PNG passthrough is the only
 * transport, so the payload is never decoded or re-encoded) and the image's
 * pixel size. */
struct ImageBuffer {
    std::string base64;
    int width = 0;
    int height = 0;

    bool empty() const { return base64.empty(); }
    size_t held_bytes() const { return base64.size(); }
};

/* One media block's geometry for the current frame, collected by the painter
 * from the block's Box (its absolute on-screen rect and the active clip).
 * `tag` is the MediaView::tag pointer returned by FrameHost::view_tag(). */
struct MediaGeometryEntry {
    const void* tag = nullptr;
    Rect abs_rect;
    Rect clip;
};

struct MediaGeometrySet {
    std::vector<MediaGeometryEntry> entries;

    void clear() { entries.clear(); }
    void add(const void* tag, Rect abs_rect, Rect clip) { entries.push_back({tag, abs_rect, clip}); }
    const MediaGeometryEntry* find(const void* tag) const;
};

/* How core sends id-less media notifications to a plugin. ui.cpp wires
 * notify to plugin_manager_notify so lib/ui/tui never includes lib/plugin. */
struct MediaTransport {
    void (*notify)(void* ctx, const char* plugin, const char* json_line) = nullptr;
    void* ctx = nullptr;
    /* Optional debug-log sink for frame-host diagnostics (the per-second fps
     * summary). ui.cpp wires it to the plugin log module; null in tests. */
    void (*debug_log)(void* ctx, const char* message) = nullptr;

    void send(std::string_view plugin, std::string_view json_line) const;
    void log(std::string_view message) const;
};

/* Terminal facts the host needs; ui.cpp computes them once at session start. */
struct MediaHostConfig {
    bool terminal_graphics = false;  // interactive terminal sink (not plain, --json, one-shot)
    bool dumb_terminal = false;      // TERM=dumb
    bool tmux = false;               // TMUX set (implies remote)
    bool remote = false;             // SSH or non-local pty
};

struct MediaCaps {
    bool graphics_kitty = false;  // graphics is "kitty" when true, "none" otherwise
    bool remote = false;
    bool shm = false;             // always false: PNG is the only transport
    bool raw = false;             // always false: PNG is the only transport
    bool png = false;
    bool operator==(const MediaCaps&) const = default;
};

enum class ProbeState { NotStarted, Pending, Kitty, None };

/* The media/theme payload, built from the active Theme's scheme/background
 * (empty background is JSON null); motion is always true. */
struct MediaTheme {
    std::string scheme = "dark";
    std::string background;  // empty means JSON null
    bool motion = true;
    bool operator==(const MediaTheme&) const = default;
};

MediaTheme media_theme_from(const Theme& theme);

/* A view title on one line: at most 120 bytes without splitting a UTF-8
 * sequence; control bytes become spaces and invalid bytes are dropped. */
std::string media_clean_title(std::string_view title);

/* The host-to-plugin notification lines ui.cpp also needs: media/close and
 * media/ack, in the same shape FrameHost emits them. */
std::string media_close_line(std::string_view view, std::string_view reason);
std::string media_ack_line(std::string_view view, uint64_t frame, bool shown, bool credit);

/* --- Input translation (Phase 6): terminal events to media/input lines ---
 *
 * Every line is {"jsonrpc":"2.0","method":"media/input","params":{"view":…,
 * "kind":…, …}}. Coordinates (`x`, `y`, and the wheel's `dx`/`dy`) are in
 * view cells, fractional: (col - visible.x) + 0.5, (row - visible.y) + 0.5,
 * clamped to the visible rect, so a clipped block counts from its visible
 * top. `pointer` carries the sub-kind in `action` (press/release/move),
 * because `params.kind` already names the media input kind. `meta` mirrors
 * `alt`: tg serve cannot tell them apart. `zoom` clamps level to 0.3–5.0. */
std::string media_pointer_line(std::string_view view, std::string_view action, double x, double y,
                               std::string_view button, Mods mods);
std::string media_wheel_line(std::string_view view, double x, double y, double dx, double dy, Mods mods);
std::string media_key_line(std::string_view view, std::string_view key, Mods mods);
std::string media_text_line(std::string_view view, std::string_view text);
std::string media_focus_line(std::string_view view, bool focused);
std::string media_navigate_line(std::string_view view, std::string_view url);
std::string media_history_line(std::string_view view, int delta);
std::string media_reload_line(std::string_view view);
std::string media_stop_line(std::string_view view);
std::string media_zoom_line(std::string_view view, double level);

/* The tg named key for a key event: a `KeyCode` name (return, escape, tab,
 * backspace, delete, insert, up, down, left, right, pageup, pagedown, home,
 * end, f1..f12), "space" for a space, or the single UTF-8 character a Char
 * inserts. */
std::string media_key_name(const KeyEvent& key);

/* Translate one terminal event for a view whose visible rect is `visible`:
 * the media/input line, or "" when the event stays local (Escape, Ctrl+C,
 * Ctrl+Z, Ctrl+\, a mouse event outside `visible`, or anything else with no
 * media meaning). Pure: nothing is sent. */
std::string media_input_event_line(std::string_view view, const Rect& visible, const InputEvent& event);

enum class MediaViewState { Pending, Live, Hidden };

/* How active a view is on screen; `media/activity` is emitted only when this
 * changes. A focused view animates fastest, a fully or mostly visible one
 * (at least half its rows inside the clip) at the visible rate, a sliver of
 * one at the background rate, and a view scrolled out of the viewport is
 * hidden: it gets no frames and its credit is withheld until it is visible
 * again. A view opens as Visible because tg's `open` defaults to it. */
enum class MediaActivity { Hidden, Background, Visible, Focused };

const char* media_activity_name(MediaActivity activity);

struct MediaPlacement {
    int cell_x = 0, cell_y = 0;
    int cols = 0, rows = 0;
    int sx = 0, sy = 0, sw = 0, sh = 0;
    bool valid = false;
    bool operator==(const MediaPlacement&) const = default;
};

struct MediaAck {
    std::string plugin;
    std::string view;
    uint64_t frame = 0;
    bool shown = false;
    bool credit = false;
};

/* One block showing a view: the same view can be embedded in more than one
 * place (the model may reference it twice), and each block gets its own tag,
 * rect, visibility and placement. `tag` is the stable pointer the app puts on
 * the block's Box (FrameHost::block_tag). */
struct MediaInstance {
    const void* tag = nullptr;
    Rect abs_rect;
    Rect visible_rect;
    bool visible = false;
    MediaPlacement placement;
    int placement_id = 1;
    bool placed = false;         // its placement is on the terminal
    bool repaint_dirty = false;  // cells inside it were rewritten
};

/* One open media view. The public fields are the planner's state; the rest
 * track what the terminal currently holds. The view-level rects and
 * `visible` mirror its primary block (the focused one, else the most visible
 * one), so activity and input keep one rect per view. */
struct MediaView {
    std::string id;
    std::string plugin;
    std::string title;
    int cols = 0, rows = 0;
    std::string kind;
    MediaViewState state = MediaViewState::Pending;
    uint64_t generation = 0;
    ImageBuffer placed;
    ImageBuffer pending;
    uint64_t pending_frame = 0;
    bool focused = false;
    MediaCaps caps;
    /* The blocks showing this view, in transcript order; instance 0 exists
     * from open_view() so view_tag() is never null for an open view. */
    std::vector<std::unique_ptr<MediaInstance>> instances;
    int focused_instance = -1;  // block that was clicked while focused

    int slot = 0;
    int image_id = 1000;
    bool has_pending = false;
    bool ready_sent = false;
    bool image_present = false;
    MediaActivity activity = MediaActivity::Visible;  // last emitted
    bool has_shown = false;        // a placement was acked shown:true once
    bool saw_frame = false;        // a frame arrived (even if dropped as hidden)
    bool was_visible = false;      // last pump()'s visibility, for the resume edge
    bool credit_withheld = false;  // last ack withheld credit; media/credit is owed
    bool geometry_known = false;
    bool visible = false;
    /* A block has been on screen at least once: until then the view counts as
     * visible to its producer, so tg renders it for a snapshot taken before
     * the reply that embeds it. */
    bool ever_visible = false;
    Rect abs_rect;
    Rect visible_rect;
    uint64_t placed_seq = 0;
    bool repaint_dirty = false;
    bool refresh_requested = false;
    bool fps_open = false;  // fps_window_ms holds an open window
    uint64_t fps_window_ms = 0;
    int fps_frames = 0;  // frames transmitted in the current window
};

enum class FrameIngestResult {
    Accepted,
    DroppedHidden,
    DroppedDims,
    DroppedBadFormat,
    DroppedTransport,
    DroppedBudget,
    NoView,
};

/* tg-agnostic registry of media views and the per-frame planner.
 *
 * Lifecycle per FrameHost::pump() + plan():
 *   pump()  - probe start/deadline, caps, media/resize, media/theme then the
 *             gated media/ready, media/activity, all via MediaTransport.
 *   plan()  - writes the probe query (first time), deletes, transmissions and
 *             placements into the frame Writer in D14's order, and queues the
 *             acks for that write.
 *   take_acks()/flush_acks() - after the backend write, hand back or send the
 *             queued media/ack lines.
 */
class FrameHost {
public:
    static constexpr size_t kMaxViews = 4;
    /* A frame's PNG base64 is at most 4 MiB (kMaxPngBase64Bytes in
     * frame_host.cpp) and a view holds at most a `placed` and a `pending`
     * buffer, so the four-view ceiling is 32 MiB. The default cap is four
     * max-size frames, which the ingest path can actually reach: a new frame
     * over it evicts the oldest `placed` buffer (within_budget()). */
    static constexpr size_t kMaxHeldBytes = 16u * 1024u * 1024u;
    static constexpr uint64_t kProbeTimeoutMs = 200;

    FrameHost(MediaHostConfig config, MediaTransport transport, size_t max_held_bytes = kMaxHeldBytes);
    ~FrameHost();
    FrameHost(const FrameHost&) = delete;
    FrameHost& operator=(const FrameHost&) = delete;

    // Plugin-driven, UI thread.
    bool open_view(std::string_view plugin, std::string_view view, std::string_view title, int cols, int rows,
                   std::string_view kind = {});
    void layout_view(std::string_view view, int cols, int rows);
    void close_view(std::string_view view);
    /* Close one view and tell its plugin (media/close with `reason`), queuing
     * its image for deletion: the view is gone from both sides. */
    void drop_view(std::string_view view, std::string_view reason);
    void set_focused(std::string_view view, bool focused);
    FrameIngestResult ingest_image(std::string_view view, uint64_t frame, ImageBuffer buffer, int cols, int rows);
    FrameIngestResult ingest_png_frame(std::string_view view, uint64_t frame, std::string_view base64, int width,
                                       int height, int cols, int rows);
    /* A media/frame whose `transport` is not "png" (never sent by a plugin
     * that speaks this protocol): acked shown:false, credit:true, nothing
     * written; the view stays open. */
    FrameIngestResult reject_frame_transport(std::string_view view, uint64_t frame);
    /* The renderer wrote cells inside `region` this frame: force a re-place. */
    void mark_repaint(const Rect& region);
    /* Pointer hit test (a MediaGeometryEntry tag): focus that view and
     * unfocus every other one. Returns the views whose focus changed followed
     * by the hit's id (present even when it was already focused); empty when
     * no view carries the tag. */
    std::vector<std::string> focus_view_by_tag(const void* tag);
    /* Esc: unfocus every view. Returns the ids that were focused. */
    std::vector<std::string> clear_focus();
    /* The view holding focus, or nullptr when none does. Focus is exclusive. */
    const MediaView* focused_view() const;
    /* Terminal input routing: when a view is focused and `e` belongs to it (a
     * mouse event inside its visible rect, a paste, or a key media_input_event_line
     * does not reserve), emit the media/input line to the view's plugin and
     * return true. Returns false when the event stays with the prompt/tree. */
    bool route_input(const InputEvent& e);
    /* Send media/close for every live view (reason `reason`) and close them,
     * queuing their images for deletion. Returns the ids that were closed. */
    std::vector<std::string> close_all_views(std::string_view reason);

    // Terminal replies (probe only).
    void on_apc(const ApcEvent& event);
    void on_da1(const Da1Event& event);

    // Frame cycle.
    void pump(uint64_t now_ms, const MediaGeometrySet& geometry, const Theme& theme, const CellMetrics& metrics);
    void plan(Writer& writer, const MediaGeometrySet& geometry, const Theme& theme);
    std::vector<MediaAck> take_acks();
    void flush_acks();
    /* The terminal no longer holds any image (a delete-all was written): clear
     * each view's image_present and placement so the next plan() retransmits
     * from `placed`. Returns true when at least one view still believed an
     * image was on the terminal. */
    bool forget_images();
    /* The alternate screen was (re-)entered (first frame, or a resume after a
     * suspend): forgets the terminal's images, writes `a=d,q=2,d=A` when it
     * held one, and asks each ready view's plugin to republish (media/resize
     * then media/refresh) so tg resets `shown`. The ask is emitted by the next
     * pump(), after its resize check, so a terminal resized while the resume
     * was pending gets the new geometry (one corrected resize, never a stale
     * one), and a view hidden at the resume is skipped and asks again when it
     * scrolls back. The next plan() retransmits each visible view from its
     * `placed` buffer without waiting for tg; a view whose buffer the
     * held-bytes budget evicted has only the refresh (D16). A view never gets
     * a second media/ready (D7), and with no view nothing is written or sent. */
    void reenter(Writer& writer);
    /* True while the terminal holds at least one of our images. */
    bool has_terminal_images() const;
    /* Views whose focus was dropped because the transcript scrolled them out
     * of view (geometry-driven, in pump()/plan()). Root drains this to keep
     * the app's focus mirror in step; empty when nothing lost focus. */
    std::vector<std::string> take_unfocused();

    // State queries.
    ProbeState probe_state() const { return probe_; }
    MediaCaps caps() const { return caps_; }
    /* The probe deadline while the probe is pending; nullopt otherwise. */
    std::optional<uint64_t> next_deadline_ms() const;
    size_t held_bytes() const;
    size_t view_count() const { return views_.size(); }
    const MediaView* find_view(std::string_view view) const;
    /* The tag of the view's first block: the same as block_tag(view, 0). */
    const void* view_tag(std::string_view view) const;
    /* The tag for the view's block `index` (0-based, in transcript order),
     * creating the instance when the app renders a new block. nullptr when
     * no such view is open. */
    const void* block_tag(std::string_view view, int index);

private:
    MediaView* find(std::string_view view);
    const MediaView* find_const(std::string_view view) const;
    MediaCaps compute_caps() const;
    void update_geometry(const MediaGeometrySet& geometry);
    void emit(const std::string& plugin, const std::string& line) const;
    /* Move one view's focus and tell its plugin (media/input focus). */
    void set_view_focus(MediaView& view, bool focused);
    void emit_activity(const MediaView& view, MediaActivity activity) const;
    void emit_credit(const MediaView& view) const;
    void emit_resize(const MediaView& view) const;
    void emit_close(const MediaView& view, std::string_view reason) const;
    void emit_refresh(const MediaView& view) const;
    void emit_ready(const MediaView& view) const;
    void emit_theme(const std::string& plugin, const MediaTheme& theme) const;
    bool within_budget(const MediaView& incoming_view, size_t incoming_bytes);
    bool compute_placement(const MediaInstance& inst, const MediaView& view, MediaPlacement& out) const;
    /* Drop every instance's placement record: the image they placed is gone. */
    static void forget_placements(MediaView& view);
    /* Make the view-level rects and `visible` follow its primary block. */
    void refresh_primary(MediaView& view);

    MediaHostConfig cfg_;
    MediaTransport transport_;
    size_t max_held_bytes_ = kMaxHeldBytes;
    ProbeState probe_ = ProbeState::NotStarted;
    uint64_t probe_deadline_ms_ = 0;
    bool probe_query_pending_ = false;
    MediaCaps caps_;
    CellMetrics metrics_;
    int cw_ = 0;
    int ch_ = 0;
    bool metrics_seen_ = false;
    std::vector<std::unique_ptr<MediaView>> views_;
    std::vector<std::pair<std::string, MediaTheme>> plugin_themes_;
    std::vector<int> pending_deletes_;
    std::vector<MediaAck> closed_acks_;
    std::vector<MediaAck> ack_queue_;
    std::vector<std::string> unfocused_;
    uint64_t seq_ = 0;
    /* reenter() ran since the last pump(): ask ready, visible views to
     * republish there. */
    bool replay_pending_ = false;
};

/* Bridges a FrameHost to the fullscreen renderer's FrameOverlay hooks.
 *
 * Constructed per frame with that frame's geometry and theme: emit() runs the
 * planner for them and view_rects() reports each block's visible rect from
 * the same geometry so the renderer can flag row-diff writes inside a block.
 * It borrows the host, geometry and theme for that frame only.
 *
 * The host-only construction is the long-lived overlay the renderer keeps for
 * enter()/clear()/leave(), which run outside any frame and only need
 * delete_all() and, on enter, the host's replay of its views (reenter()); its
 * emit() writes nothing and its view_rects() is empty. */
class FrameHostOverlay final : public FrameOverlay {
public:
    FrameHostOverlay(FrameHost& host, const MediaGeometrySet& geometry, const Theme& theme);
    explicit FrameHostOverlay(FrameHost& host);
    void emit(Writer& writer) override;
    void delete_all(Writer& writer) override;
    void reenter(Writer& writer) override;
    const std::vector<Rect>& view_rects() const override { return view_rects_; }
    void cells_written(const std::vector<Rect>& written) override;

private:
    FrameHost& host_;
    const MediaGeometrySet* geometry_ = nullptr;
    const Theme* theme_ = nullptr;
    std::vector<Rect> view_rects_;
};

}  // namespace tui
