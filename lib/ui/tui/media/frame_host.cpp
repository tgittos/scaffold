#include "frame_host.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "kitty_graphics.hpp"

namespace tui {

namespace {

constexpr size_t kMaxPngBase64Bytes = 4u * 1024u * 1024u;
constexpr int kMaxFrameDimension = 8192;
constexpr int kMaxTitleBytes = 120;
constexpr size_t kMaxViewIdLength = 64;

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out;
}

const char* json_bool(bool v) { return v ? "true" : "false"; }

bool valid_view_id(std::string_view id) {
    if (id.empty() || id.size() > kMaxViewIdLength) return false;
    for (char c : id) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                        c == '-';
        if (!ok) return false;
    }
    return true;
}

bool valid_png_base64(std::string_view s) {
    if (s.empty() || s.size() > kMaxPngBase64Bytes || s.size() % 4 != 0) return false;
    size_t padding = 0;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (c == '=') {
            padding++;
            if (i + 1 < s.size() && s[i + 1] != '=') return false;
            if (padding > 2) return false;
            continue;
        }
        if (padding > 0) return false;
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' ||
                        c == '/';
        if (!ok) return false;
    }
    return true;
}

std::string theme_json(const MediaTheme& t) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/theme\",\"params\":{\"scheme\":\"";
    out += json_escape(t.scheme);
    out += "\",\"background\":";
    if (t.background.empty()) {
        out += "null";
    } else {
        out += "\"";
        out += json_escape(t.background);
        out += "\"";
    }
    out += ",\"motion\":";
    out += json_bool(t.motion);
    out += "}}";
    return out;
}

}  // namespace

/* One display line, at most kMaxTitleBytes bytes without splitting a UTF-8
 * sequence; control bytes become spaces and invalid bytes are dropped. */
std::string media_clean_title(std::string_view title) {
    std::string out;
    out.reserve(std::min(title.size(), (size_t)kMaxTitleBytes));
    size_t i = 0;
    while (i < title.size()) {
        const unsigned char c = (unsigned char)title[i];
        if (c < 0x20 || c == 0x7f) {
            if (out.size() >= (size_t)kMaxTitleBytes) break;
            out += ' ';
            i++;
            continue;
        }
        size_t seq = 0;
        if (c < 0x80) seq = 1;
        else if ((c & 0xE0) == 0xC0) seq = 2;
        else if ((c & 0xF0) == 0xE0) seq = 3;
        else if ((c & 0xF8) == 0xF0) seq = 4;
        if (seq == 0 || i + seq > title.size()) {
            i++;
            continue;
        }
        bool valid = true;
        for (size_t k = 1; k < seq; k++) {
            if (((unsigned char)title[i + k] & 0xC0) != 0x80) valid = false;
        }
        if (!valid) {
            i++;
            continue;
        }
        if (out.size() + seq > (size_t)kMaxTitleBytes) break;
        out.append(title.data() + i, seq);
        i += seq;
    }
    return out;
}

std::string media_close_line(std::string_view view, std::string_view reason) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"params\":{\"view\":\"";
    out += json_escape(view);
    out += "\",\"reason\":\"";
    out += json_escape(reason);
    out += "\"}}";
    return out;
}

std::string media_ack_line(std::string_view view, uint64_t frame, bool shown, bool credit) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/ack\",\"params\":{\"view\":\"";
    out += json_escape(view);
    out += "\",\"frame\":";
    out += std::to_string(frame);
    out += ",\"shown\":";
    out += json_bool(shown);
    out += ",\"credit\":";
    out += json_bool(credit);
    out += "}}";
    return out;
}

const MediaGeometryEntry* MediaGeometrySet::find(const void* tag) const {
    if (!tag) return nullptr;
    for (const MediaGeometryEntry& e : entries) {
        if (e.tag == tag) return &e;
    }
    return nullptr;
}

void MediaTransport::send(std::string_view plugin, std::string_view json_line) const {
    if (!notify) return;
    std::string p(plugin);
    std::string line(json_line);
    notify(ctx, p.c_str(), line.c_str());
}

MediaTheme media_theme_from(const Theme& theme) {
    MediaTheme t;
    t.scheme = theme.scheme.empty() ? "dark" : theme.scheme;
    t.background = theme.background;
    t.motion = true;
    return t;
}

FrameHost::FrameHost(MediaHostConfig config, MediaTransport transport)
    : cfg_(config), transport_(transport) {}

FrameHost::~FrameHost() = default;

void FrameHost::emit(const std::string& plugin, const std::string& line) const { transport_.send(plugin, line); }

void FrameHost::emit_theme(const std::string& plugin, const MediaTheme& theme) const {
    emit(plugin, theme_json(theme));
}

void FrameHost::emit_ready(const MediaView& view) const {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/ready\",\"params\":{\"view\":\"";
    out += json_escape(view.id);
    out += "\",\"cols\":";
    out += std::to_string(view.cols);
    out += ",\"rows\":";
    out += std::to_string(view.rows);
    out += ",\"pixels\":{\"cw\":";
    out += std::to_string(cw_);
    out += ",\"ch\":";
    out += std::to_string(ch_);
    out += "},\"terminal\":{\"cols\":";
    out += std::to_string(metrics_.cols);
    out += ",\"rows\":";
    out += std::to_string(metrics_.rows);
    out += "},\"focused\":";
    out += json_bool(view.focused);
    out += ",\"caps\":{\"graphics\":\"";
    out += caps_.graphics_kitty ? "kitty" : "none";
    out += "\",\"remote\":";
    out += json_bool(caps_.remote);
    out += ",\"shm\":";
    out += json_bool(caps_.shm);
    out += ",\"raw\":";
    out += json_bool(caps_.raw);
    out += ",\"png\":";
    out += json_bool(caps_.png);
    out += "}}}";
    emit(view.plugin, out);
}

void FrameHost::emit_resize(const MediaView& view) const {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/resize\",\"params\":{\"view\":\"";
    out += json_escape(view.id);
    out += "\",\"cols\":";
    out += std::to_string(view.cols);
    out += ",\"rows\":";
    out += std::to_string(view.rows);
    out += ",\"pixels\":{\"cw\":";
    out += std::to_string(cw_);
    out += ",\"ch\":";
    out += std::to_string(ch_);
    out += "}}}";
    emit(view.plugin, out);
}

void FrameHost::emit_refresh(const MediaView& view) const {
    emit(view.plugin, "{\"jsonrpc\":\"2.0\",\"method\":\"media/refresh\",\"params\":{\"view\":\"" + json_escape(view.id) + "\"}}");
}

void FrameHost::emit_close(const MediaView& view, std::string_view reason) const {
    emit(view.plugin, media_close_line(view.id, reason));
}

MediaCaps FrameHost::compute_caps() const {
    MediaCaps caps;
    caps.remote = cfg_.remote || cfg_.tmux;
    caps.graphics_kitty = cfg_.terminal_graphics && probe_ == ProbeState::Kitty;
    if (!caps.graphics_kitty) return caps;
    caps.shm = !caps.remote && cfg_.shm_available;
    caps.raw = caps.shm && cfg_.transport != MediaTransportPreference::Png;
    caps.png = true;
    return caps;
}

MediaView* FrameHost::find(std::string_view view) {
    for (auto& up : views_) {
        if (up->id == view) return up.get();
    }
    return nullptr;
}

const MediaView* FrameHost::find_const(std::string_view view) const {
    for (const auto& up : views_) {
        if (up->id == view) return up.get();
    }
    return nullptr;
}

const MediaView* FrameHost::find_view(std::string_view view) const { return find_const(view); }

const void* FrameHost::view_tag(std::string_view view) const {
    const MediaView* v = find_const(view);
    return v ? v->tag : nullptr;
}

size_t FrameHost::held_bytes() const {
    size_t total = 0;
    for (const auto& up : views_) total += up->placed.held_bytes() + up->pending.held_bytes();
    return total;
}

void FrameHost::update_geometry(const MediaGeometrySet& geometry) {
    for (auto& up : views_) {
        MediaView& v = *up;
        v.geometry_known = true;
        const MediaGeometryEntry* entry = geometry.find(v.tag);
        if (!entry) {
            v.visible = false;
            v.abs_rect = {};
            v.visible_rect = {};
            continue;
        }
        v.abs_rect = entry->abs_rect;
        v.visible_rect = entry->abs_rect.intersect(entry->clip);
        v.visible = v.visible_rect.w > 0 && v.visible_rect.h > 0;
    }
}

bool FrameHost::open_view(std::string_view plugin, std::string_view view, std::string_view title, int cols, int rows,
                          std::string_view kind) {
    if (!valid_view_id(view)) {
        std::string line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"view\":\"";
        line += json_escape(view);
        line += "\",\"reason\":\"bad view id\"}";
        emit(std::string(plugin), line);
        return false;
    }
    if (find_const(view)) {
        std::string line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"view\":\"";
        line += json_escape(view);
        line += "\",\"reason\":\"duplicate view\"}";
        emit(std::string(plugin), line);
        return false;
    }
    if (views_.size() >= kMaxViews) {
        std::string line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"view\":\"";
        line += json_escape(view);
        line += "\",\"reason\":\"too many views\"}";
        emit(std::string(plugin), line);
        return false;
    }

    int slot = -1;
    for (int candidate = 0; candidate < (int)kMaxViews; candidate++) {
        bool used = false;
        for (const auto& up : views_) {
            if (up->slot == candidate) {
                used = true;
                break;
            }
        }
        if (!used) {
            slot = candidate;
            break;
        }
    }
    if (slot < 0) return false;

    auto v = std::make_unique<MediaView>();
    v->plugin = std::string(plugin);
    v->id = std::string(view);
    v->title = media_clean_title(title);
    v->kind = std::string(kind);
    v->cols = std::max(1, cols);
    v->rows = std::max(1, rows);
    v->slot = slot;
    v->image_id = 1000 + slot;
    v->tag = v.get();
    views_.push_back(std::move(v));
    return true;
}

void FrameHost::layout_view(std::string_view view, int cols, int rows) {
    MediaView* v = find(view);
    if (!v) return;
    v->cols = std::max(1, cols);
    v->rows = std::max(1, rows);
}

void FrameHost::close_view(std::string_view view) {
    for (auto it = views_.begin(); it != views_.end(); ++it) {
        if ((*it)->id != view) continue;
        MediaView& v = **it;
        if (v.image_present) {
            if (std::find(pending_deletes_.begin(), pending_deletes_.end(), v.image_id) == pending_deletes_.end())
                pending_deletes_.push_back(v.image_id);
        }
        if (v.has_pending) closed_acks_.push_back({v.plugin, v.id, v.pending_frame, false, false});
        views_.erase(it);
        return;
    }
}

void FrameHost::set_focused(std::string_view view, bool focused) {
    MediaView* v = find(view);
    if (!v || v->focused == focused) return;
    v->focused = focused;
    v->repaint_dirty = true;
}

std::string FrameHost::focus_view_by_tag(const void* tag) {
    if (!tag) return {};
    MediaView* hit = nullptr;
    for (auto& up : views_) {
        if (up->tag == tag) hit = up.get();
    }
    if (!hit) return {};
    for (auto& up : views_) up->focused = up.get() == hit;
    hit->repaint_dirty = true;
    return hit->id;
}

std::vector<std::string> FrameHost::clear_focus() {
    std::vector<std::string> cleared;
    for (auto& up : views_) {
        if (!up->focused) continue;
        up->focused = false;
        up->repaint_dirty = true;
        cleared.push_back(up->id);
    }
    return cleared;
}

std::optional<uint64_t> FrameHost::next_deadline_ms() const {
    if (probe_ != ProbeState::Pending) return std::nullopt;
    return probe_deadline_ms_;
}

void FrameHost::mark_repaint(const Rect& region) {
    for (auto& up : views_) {
        MediaView& v = *up;
        const Rect r = v.abs_rect.intersect(region);
        if (r.w > 0 && r.h > 0) v.repaint_dirty = true;
    }
}

bool FrameHost::compute_placement(const MediaView& view, MediaPlacement& out) const {
    if (!view.visible) return false;
    MediaPlacement p;
    p.cell_x = view.visible_rect.x;
    p.cell_y = view.visible_rect.y;
    p.cols = view.visible_rect.w;
    p.rows = view.visible_rect.h;
    const int left = view.visible_rect.x - view.abs_rect.x;
    const int top = view.visible_rect.y - view.abs_rect.y;
    const bool clipped = left > 0 || top > 0 || view.visible_rect.w < view.abs_rect.w ||
                         view.visible_rect.h < view.abs_rect.h;
    if (clipped && cw_ > 0 && ch_ > 0) {
        p.sx = left * cw_;
        p.sy = top * ch_;
        p.sw = view.visible_rect.w * cw_;
        p.sh = view.visible_rect.h * ch_;
        if (view.placed.width > 0 && view.placed.height > 0) {
            if (p.sx > view.placed.width) p.sx = view.placed.width;
            if (p.sy > view.placed.height) p.sy = view.placed.height;
            p.sw = std::min(p.sw, view.placed.width - p.sx);
            p.sh = std::min(p.sh, view.placed.height - p.sy);
        }
        if (p.sw <= 0 || p.sh <= 0) return false;
    }
    p.valid = true;
    out = p;
    return true;
}

bool FrameHost::within_budget(const MediaView& incoming_view, size_t incoming_bytes) {
    size_t total = 0;
    for (const auto& up : views_) {
        total += up->placed.held_bytes();
        /* The incoming frame replaces incoming_view's pending slot, so its
         * held bytes are not part of the total it has to fit into. */
        if (up.get() != &incoming_view) total += up->pending.held_bytes();
    }
    while (total + incoming_bytes > kMaxHeldBytes) {
        MediaView* oldest = nullptr;
        for (auto& up : views_) {
            MediaView& v = *up;
            if (v.placed.empty()) continue;
            if (!oldest || v.placed_seq < oldest->placed_seq) oldest = &v;
        }
        if (!oldest) break;
        total -= oldest->placed.held_bytes();
        oldest->placed = ImageBuffer{};
    }
    return total + incoming_bytes <= kMaxHeldBytes;
}

FrameIngestResult FrameHost::ingest_image(std::string_view view, uint64_t frame, ImageBuffer buffer, int cols,
                                          int rows) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;

    /* A frame for a terminal without graphics or a view that is not on screen
     * is dropped without holding bytes. */
    if (!cfg_.terminal_graphics || probe_ == ProbeState::None || (v->geometry_known && !v->visible)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedHidden;
    }

    if (buffer.width <= 0 || buffer.height <= 0 || buffer.width > kMaxFrameDimension ||
        buffer.height > kMaxFrameDimension || cols <= 0 || rows <= 0) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }

    if (buffer.format == ImageFormat::Png) {
        if (!valid_png_base64(buffer.base64)) {
            ack_queue_.push_back({v->plugin, v->id, frame, false, false});
            return FrameIngestResult::DroppedBadFormat;
        }
    } else {
        const int bpp = image_bpp(buffer.format);
        const size_t need = (size_t)buffer.width * (size_t)buffer.height * (size_t)bpp;
        if (bpp == 0 || need > kMaxShmBytes || buffer.pixels.size() != need) {
            ack_queue_.push_back({v->plugin, v->id, frame, false, false});
            return FrameIngestResult::DroppedBadFormat;
        }
    }

    if (cw_ > 0 && ch_ > 0) {
        const long long expected_w = (long long)cols * cw_;
        const long long expected_h = (long long)rows * ch_;
        if (std::abs((long long)buffer.width - expected_w) > 1 ||
            std::abs((long long)buffer.height - expected_h) > 1) {
            /* A stale frame for the previous geometry: drop it and ask for a
             * resize + republish so the producer catches up. */
            ack_queue_.push_back({v->plugin, v->id, frame, false, true});
            emit_resize(*v);
            emit_refresh(*v);
            return FrameIngestResult::DroppedDims;
        }
    }

    if (!within_budget(*v, buffer.held_bytes())) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBudget;
    }

    if (v->has_pending) ack_queue_.push_back({v->plugin, v->id, v->pending_frame, false, true});
    v->pending = std::move(buffer);
    v->has_pending = true;
    v->pending_frame = frame;
    v->generation++;
    v->refresh_requested = false;
    return FrameIngestResult::Accepted;
}

FrameIngestResult FrameHost::ingest_shm_frame(std::string_view view, uint64_t frame, std::string_view suffix,
                                              std::string_view format, int width, int height, int cols, int rows) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;

    if (!shm_valid_name(suffix)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, true});
        emit_close(*v, "bad shm name");
        close_view(view);
        return FrameIngestResult::DroppedBadName;
    }

    if (!cfg_.terminal_graphics || probe_ == ProbeState::None || (v->geometry_known && !v->visible)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedHidden;
    }

    ImageFormat fmt = ImageFormat::Rgb;
    if (format == "rgb") {
        fmt = ImageFormat::Rgb;
    } else if (format == "rgba") {
        fmt = ImageFormat::Rgba;
    } else {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }
    if (width <= 0 || height <= 0 || width > kMaxFrameDimension || height > kMaxFrameDimension || cols <= 0 ||
        rows <= 0) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }
    const size_t expected = (size_t)width * (size_t)height * (size_t)image_bpp(fmt);
    if (expected > kMaxShmBytes) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }

    ImageBuffer buffer;
    buffer.width = width;
    buffer.height = height;
    buffer.format = fmt;
    const ShmResult copied = shm_open_and_copy(suffix, expected, &buffer);
    if (copied != ShmResult::Ok) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, true});
        emit_refresh(*v);
        return FrameIngestResult::DroppedShm;
    }
    return ingest_image(view, frame, std::move(buffer), cols, rows);
}

FrameIngestResult FrameHost::ingest_shm_copy_failure(std::string_view view, uint64_t frame, ShmResult copy) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;
    ack_queue_.push_back({v->plugin, v->id, frame, false, true});
    if (copy == ShmResult::BadName) {
        emit_close(*v, "bad shm name");
        close_view(view);
        return FrameIngestResult::DroppedBadName;
    }
    emit_refresh(*v);
    return FrameIngestResult::DroppedShm;
}

FrameIngestResult FrameHost::ingest_png_frame(std::string_view view, uint64_t frame, std::string_view base64,
                                              int width, int height, int cols, int rows) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;
    if (!valid_png_base64(base64)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }
    ImageBuffer buffer;
    buffer.format = ImageFormat::Png;
    buffer.base64 = std::string(base64);
    buffer.width = width;
    buffer.height = height;
    return ingest_image(view, frame, std::move(buffer), cols, rows);
}

void FrameHost::on_apc(const ApcEvent& event) {
    if (probe_ != ProbeState::Pending) return;
    const ProbeReply reply = classify_probe(event);
    if (reply == ProbeReply::Kitty) {
        probe_ = ProbeState::Kitty;
        probe_query_pending_ = false;
        caps_ = compute_caps();
    } else if (reply == ProbeReply::None) {
        probe_ = ProbeState::None;
        probe_query_pending_ = false;
        caps_ = compute_caps();
    }
}

void FrameHost::on_da1(const Da1Event& event) {
    if (probe_ != ProbeState::Pending) return;
    if (classify_probe(event) == ProbeReply::None) {
        probe_ = ProbeState::None;
        probe_query_pending_ = false;
        caps_ = compute_caps();
    }
}

void FrameHost::pump(uint64_t now_ms, const MediaGeometrySet& geometry, const Theme& theme,
                     const CellMetrics& metrics) {
    const CellMetrics old_metrics = metrics_;
    const int old_cw = cw_;
    const int old_ch = ch_;
    const bool had_metrics = metrics_seen_;

    metrics_ = metrics;
    metrics_seen_ = true;
    cw_ = (metrics.cols > 0 && metrics.px_w > 0) ? std::max(1, (metrics.px_w + metrics.cols / 2) / metrics.cols) : 0;
    ch_ = (metrics.rows > 0 && metrics.px_h > 0) ? std::max(1, (metrics.px_h + metrics.rows / 2) / metrics.rows) : 0;

    update_geometry(geometry);
    if (views_.empty()) return;  // dormant: no probe, no bytes, no notifications
    if (cfg_.probe_shm && !shm_probed_) {
        cfg_.shm_available = shm_available_probe();
        shm_probed_ = true;
    }

    if (probe_ == ProbeState::NotStarted) {
        if (cfg_.terminal_graphics && !cfg_.dumb_terminal && !cfg_.tmux) {
            probe_ = ProbeState::Pending;
            probe_deadline_ms_ = now_ms + kProbeTimeoutMs;
            probe_query_pending_ = true;
        } else {
            probe_ = ProbeState::None;
        }
    } else if (probe_ == ProbeState::Pending && now_ms >= probe_deadline_ms_) {
        probe_ = ProbeState::None;
        probe_query_pending_ = false;
    }
    caps_ = compute_caps();
    for (auto& up : views_) up->caps = caps_;
    if (probe_ == ProbeState::Pending) return;

    const bool metrics_changed = had_metrics && (metrics.cols != old_metrics.cols || metrics.rows != old_metrics.rows ||
                                                 cw_ != old_cw || ch_ != old_ch);
    if (metrics_changed && caps_.graphics_kitty) {
        for (const auto& up : views_) {
            if (up->ready_sent) emit_resize(*up);
        }
    }

    const MediaTheme theme_now = media_theme_from(theme);
    std::vector<std::string> plugins;
    for (const auto& up : views_) {
        if (std::find(plugins.begin(), plugins.end(), up->plugin) == plugins.end()) plugins.push_back(up->plugin);
    }
    for (const std::string& plugin : plugins) {
        bool any_ready = false;
        for (const auto& up : views_) {
            if (up->plugin == plugin && !up->ready_sent) any_ready = true;
        }
        auto theme_it = plugin_themes_.begin();
        for (; theme_it != plugin_themes_.end(); ++theme_it) {
            if (theme_it->first == plugin) break;
        }
        const bool theme_sent = theme_it != plugin_themes_.end();
        if (!theme_sent && any_ready) {
            emit_theme(plugin, theme_now);
            plugin_themes_.push_back({plugin, theme_now});
        } else if (theme_sent && !(theme_it->second == theme_now)) {
            emit_theme(plugin, theme_now);
            theme_it->second = theme_now;
        }
        if (!any_ready) continue;
        for (auto& up : views_) {
            MediaView& v = *up;
            if (v.plugin != plugin || v.ready_sent) continue;
            emit_ready(v);
            v.ready_sent = true;
            v.caps = caps_;
        }
    }

    if (caps_.graphics_kitty) {
        for (auto& up : views_) {
            MediaView& v = *up;
            if (!v.ready_sent) continue;
            if (!v.visible && !v.activity_hidden) {
                emit(v.plugin, "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"" + json_escape(v.id) +
                                   "\",\"activity\":\"hidden\"}}");
                v.activity_hidden = true;
            } else if (v.visible && v.activity_hidden) {
                emit(v.plugin, "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"" + json_escape(v.id) +
                                   "\",\"activity\":\"visible\"}}");
                v.activity_hidden = false;
            }
        }
    }
}

void FrameHost::plan(Writer& writer, const MediaGeometrySet& geometry, const Theme& theme) {
    (void)theme;
    if (!views_.empty()) update_geometry(geometry);

    if (probe_query_pending_) {
        if (probe_ == ProbeState::Pending) writer.text(probe_query());
        probe_query_pending_ = false;
    }

    // 1. Deletes for views that vanished, closed, or became hidden.
    for (int id : pending_deletes_) writer.text(delete_image(id));
    pending_deletes_.clear();
    for (const MediaAck& ack : closed_acks_) ack_queue_.push_back(ack);
    closed_acks_.clear();

    const bool resolved = probe_ == ProbeState::Kitty || probe_ == ProbeState::None;
    if (resolved) {
        for (auto& up : views_) {
            MediaView& v = *up;
            if (v.image_present && (!v.visible || !caps_.graphics_kitty)) {
                writer.text(delete_image(v.image_id));
                v.image_present = false;
                v.placement.valid = false;
            }
        }
    }
    if (!resolved) return;

    // 2/3. Transmit and place per view, slot order.
    for (auto& up : views_) {
        MediaView& v = *up;

        if (!caps_.graphics_kitty) {
            if (v.has_pending) {
                ack_queue_.push_back({v.plugin, v.id, v.pending_frame, false, false});
                v.has_pending = false;
                v.pending = ImageBuffer{};
                v.pending_frame = 0;
            }
            v.placed = ImageBuffer{};
            v.placement.valid = false;
            v.state = MediaViewState::Hidden;
            continue;
        }

        if (!v.visible) {
            if (v.has_pending) {
                ack_queue_.push_back({v.plugin, v.id, v.pending_frame, false, false});
                v.has_pending = false;
                v.pending = ImageBuffer{};
                v.pending_frame = 0;
            }
            v.placement.valid = false;
            v.state = MediaViewState::Hidden;
            continue;
        }

        bool transmitted_now = false;
        if (v.has_pending) {
            if (v.image_present) {
                writer.text(delete_image(v.image_id));
                v.image_present = false;
                v.placement.valid = false;
            }
            const ImageBuffer& next = v.pending;
            if (next.format == ImageFormat::Png) {
                writer.text(transmit_png(v.image_id, next.base64));
            } else {
                transmit_raw(writer, v.image_id, (int)next.format, next.width, next.height,
                             std::string_view((const char*)next.pixels.data(), next.pixels.size()));
            }
            v.image_present = true;
            transmitted_now = true;
            v.placed = std::move(v.pending);
            v.pending = ImageBuffer{};
            v.placed_seq = ++seq_;
            v.has_pending = false;
            const uint64_t placed_frame = v.pending_frame;
            v.pending_frame = 0;
            ack_queue_.push_back({v.plugin, v.id, placed_frame, true, true});
            v.refresh_requested = false;
            v.repaint_dirty = true;
        } else if (!v.image_present && !v.placed.empty()) {
            writer.text(delete_image(v.image_id));
            const ImageBuffer& kept = v.placed;
            if (kept.format == ImageFormat::Png) {
                writer.text(transmit_png(v.image_id, kept.base64));
            } else {
                transmit_raw(writer, v.image_id, (int)kept.format, kept.width, kept.height,
                             std::string_view((const char*)kept.pixels.data(), kept.pixels.size()));
            }
            v.image_present = true;
            transmitted_now = true;
            v.repaint_dirty = true;
        } else if (!v.image_present && v.placed.empty() && v.generation > 0 && !v.has_pending &&
                   !v.refresh_requested) {
            emit_refresh(v);
            v.refresh_requested = true;
        }

        if (v.image_present) {
            MediaPlacement p;
            if (!compute_placement(v, p)) {
                v.placement.valid = false;
            } else {
                if (transmitted_now || !(p == v.placement) || v.repaint_dirty) {
                    writer.to(p.cell_y, p.cell_x);
                    writer.text(place(v.image_id, v.placement_id, p.cols, p.rows, p.sx, p.sy, p.sw, p.sh));
                    v.placement = p;
                }
                v.state = MediaViewState::Live;
            }
            v.repaint_dirty = false;
        } else {
            v.placement.valid = false;
        }
    }
}

std::vector<MediaAck> FrameHost::take_acks() {
    std::vector<MediaAck> out = std::move(ack_queue_);
    ack_queue_.clear();
    return out;
}

void FrameHost::flush_acks() {
    for (const MediaAck& ack : take_acks()) emit(ack.plugin, media_ack_line(ack.view, ack.frame, ack.shown, ack.credit));
}

FrameHostOverlay::FrameHostOverlay(FrameHost& host, const MediaGeometrySet& geometry, const Theme& theme)
    : host_(host), geometry_(geometry), theme_(theme) {
    for (const MediaGeometryEntry& entry : geometry.entries) {
        const Rect visible = entry.abs_rect.intersect(entry.clip);
        if (entry.tag && visible.w > 0 && visible.h > 0) view_rects_.push_back(visible);
    }
}

void FrameHostOverlay::emit(Writer& writer) { host_.plan(writer, geometry_, theme_); }

void FrameHostOverlay::delete_all(Writer& writer) { writer.text(::tui::delete_all()); }

void FrameHostOverlay::cells_written(const std::vector<Rect>& written) {
    for (const Rect& rect : written) host_.mark_repaint(rect);
}

}  // namespace tui
