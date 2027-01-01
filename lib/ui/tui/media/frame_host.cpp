#include "frame_host.hpp"

#include <algorithm>
#include <cmath>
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

/* A JSON number without trailing zeros: 0, -1, 1.5, 0.5. */
std::string json_number(double v) {
    if (v == 0) return "0";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

void append_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

/* The pointer/wheel/key modifier fields; meta mirrors alt (tg serve maps both
 * to the same modifier). */
std::string mods_json(Mods m) {
    std::string out = "\"shift\":";
    out += json_bool(m.shift);
    out += ",\"alt\":";
    out += json_bool(m.alt);
    out += ",\"ctrl\":";
    out += json_bool(m.ctrl);
    out += ",\"meta\":";
    out += json_bool(m.alt);
    return out;
}

/* The start of a media/input line with `kind`, view first. */
std::string input_head(std::string_view view, std::string_view kind) {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"";
    out += json_escape(view);
    out += "\",\"kind\":\"";
    out += kind;
    out += "\"";
    return out;
}

/* A cell coordinate in view cells: 0.5 for the visible rect's first cell. */
double axis_coordinate(int cell, int origin, int size) {
    const int clamped = size > 0 ? std::clamp(cell, origin, origin + size - 1) : origin;
    return static_cast<double>(clamped - origin) + 0.5;
}

const char* button_name(int button) {
    switch (button) {
        case 1: return "middle";
        case 2: return "right";
        default: return "left";
    }
}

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

std::string media_pointer_line(std::string_view view, std::string_view action, double x, double y,
                               std::string_view button, Mods mods) {
    std::string out = input_head(view, "pointer");
    out += ",\"action\":\"";
    out += action;
    out += "\",\"x\":";
    out += json_number(x);
    out += ",\"y\":";
    out += json_number(y);
    out += ",\"button\":\"";
    out += button;
    out += "\",";
    out += mods_json(mods);
    out += "}}";
    return out;
}

std::string media_wheel_line(std::string_view view, double x, double y, double dx, double dy, Mods mods) {
    std::string out = input_head(view, "wheel");
    out += ",\"x\":";
    out += json_number(x);
    out += ",\"y\":";
    out += json_number(y);
    out += ",\"dx\":";
    out += json_number(dx);
    out += ",\"dy\":";
    out += json_number(dy);
    out += ",";
    out += mods_json(mods);
    out += "}}";
    return out;
}

std::string media_key_line(std::string_view view, std::string_view key, Mods mods) {
    std::string out = input_head(view, "key");
    out += ",\"key\":\"";
    out += json_escape(key);
    out += "\",";
    out += mods_json(mods);
    out += "}}";
    return out;
}

std::string media_text_line(std::string_view view, std::string_view text) {
    return input_head(view, "text") + ",\"text\":\"" + json_escape(text) + "\"}}";
}

std::string media_focus_line(std::string_view view, bool focused) {
    return input_head(view, "focus") + ",\"focused\":" + json_bool(focused) + "}}";
}

std::string media_navigate_line(std::string_view view, std::string_view url) {
    return input_head(view, "navigate") + ",\"url\":\"" + json_escape(url) + "\"}}";
}

std::string media_history_line(std::string_view view, int delta) {
    return input_head(view, "history") + ",\"delta\":" + std::to_string(delta) + "}}";
}

std::string media_reload_line(std::string_view view) { return input_head(view, "reload") + "}}"; }

std::string media_stop_line(std::string_view view) { return input_head(view, "stop") + "}}"; }

std::string media_zoom_line(std::string_view view, double level) {
    const double clamped = std::clamp(level, 0.3, 5.0);
    return input_head(view, "zoom") + ",\"level\":" + json_number(clamped) + "}}";
}

std::string media_key_name(const KeyEvent& key) {
    switch (key.code) {
        case KeyCode::Char: {
            if (key.ch == U' ') return "space";
            if (!key.text.empty()) return key.text;
            std::string out;
            append_utf8(out, key.ch);
            return out;
        }
        case KeyCode::Enter: return "return";
        case KeyCode::Tab: return "tab";
        case KeyCode::Backspace: return "backspace";
        case KeyCode::Escape: return "escape";
        case KeyCode::Up: return "up";
        case KeyCode::Down: return "down";
        case KeyCode::Left: return "left";
        case KeyCode::Right: return "right";
        case KeyCode::Home: return "home";
        case KeyCode::End: return "end";
        case KeyCode::PageUp: return "pageup";
        case KeyCode::PageDown: return "pagedown";
        case KeyCode::Insert: return "insert";
        case KeyCode::Delete: return "delete";
        case KeyCode::F1: return "f1";
        case KeyCode::F2: return "f2";
        case KeyCode::F3: return "f3";
        case KeyCode::F4: return "f4";
        case KeyCode::F5: return "f5";
        case KeyCode::F6: return "f6";
        case KeyCode::F7: return "f7";
        case KeyCode::F8: return "f8";
        case KeyCode::F9: return "f9";
        case KeyCode::F10: return "f10";
        case KeyCode::F11: return "f11";
        case KeyCode::F12: return "f12";
    }
    return {};
}

namespace {

/* Keys the prompt keeps: Ctrl+C (SIGINT), Ctrl+Z (SIGTSTP), Ctrl+\ (SIGQUIT)
 * and Escape (Root unfocuses the view). Global keymap chords are reserved by
 * Root, which owns the keymap. */
bool reserved_key(const KeyEvent& key) {
    if (key.code == KeyCode::Escape) return true;
    if (key.code != KeyCode::Char || !key.mods.ctrl || key.mods.alt || key.mods.shift) return false;
    return key.ch == U'c' || key.ch == U'z' || key.ch == U'\\';
}

}  // namespace

std::string media_input_event_line(std::string_view view, const Rect& visible, const InputEvent& event) {
    if (const KeyEvent* key = std::get_if<KeyEvent>(&event)) {
        if (reserved_key(*key)) return "";
        return media_key_line(view, media_key_name(*key), key->mods);
    }
    if (const PasteEvent* paste = std::get_if<PasteEvent>(&event)) {
        if (paste->text.empty()) return "";
        return media_text_line(view, paste->text);
    }
    const MouseEvent* m = std::get_if<MouseEvent>(&event);
    if (m == nullptr || !visible.contains(m->at)) return "";
    const double x = axis_coordinate(m->at.x, visible.x, visible.w);
    const double y = axis_coordinate(m->at.y, visible.y, visible.h);
    switch (m->kind) {
        case MouseEvent::WheelUp: return media_wheel_line(view, x, y, 0, -1, m->mods);
        case MouseEvent::WheelDown: return media_wheel_line(view, x, y, 0, 1, m->mods);
        case MouseEvent::Press: return media_pointer_line(view, "press", x, y, button_name(m->button), m->mods);
        case MouseEvent::Release: return media_pointer_line(view, "release", x, y, button_name(m->button), m->mods);
        case MouseEvent::Move: return media_pointer_line(view, "move", x, y, button_name(m->button), m->mods);
    }
    return "";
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

void MediaTransport::log(std::string_view message) const {
    if (!debug_log) return;
    std::string m(message);
    debug_log(ctx, m.c_str());
}

const char* media_activity_name(MediaActivity activity) {
    switch (activity) {
        case MediaActivity::Focused: return "focused";
        case MediaActivity::Visible: return "visible";
        case MediaActivity::Background: return "background";
        case MediaActivity::Hidden: return "hidden";
    }
    return "hidden";
}

namespace {

/* What the painter's geometry says the view's activity is: focus outranks
 * visibility, a view with less than half its rows inside the clip (or less
 * than half its columns) only gets the background rate, and one clipped to
 * nothing is hidden. */
MediaActivity activity_of(const MediaView& v) {
    /* A view with no block yet (opened for a reply that has not embedded it)
     * keeps the visible rate: tg has to render it for a snapshot taken before
     * that reply. Once a block has been on screen and scrolled away, it is
     * hidden as usual. */
    if (!v.visible) return v.ever_visible ? MediaActivity::Hidden : MediaActivity::Visible;
    if (v.focused) return MediaActivity::Focused;
    if ((v.abs_rect.h > 0 && v.visible_rect.h * 2 < v.abs_rect.h) ||
        (v.abs_rect.w > 0 && v.visible_rect.w * 2 < v.abs_rect.w))
        return MediaActivity::Background;
    return MediaActivity::Visible;
}

}  // namespace

MediaTheme media_theme_from(const Theme& theme) {
    MediaTheme t;
    t.scheme = theme.scheme.empty() ? "dark" : theme.scheme;
    t.background = theme.background;
    t.motion = true;
    return t;
}

FrameHost::FrameHost(MediaHostConfig config, MediaTransport transport, size_t max_held_bytes)
    : cfg_(config), transport_(transport), max_held_bytes_(max_held_bytes) {}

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
    /* D1: the terminal geometry rides along, distinct from the block budget
     * in cols/rows, so the plugin knows whether the pty winsize changed. */
    out += "},\"terminal\":{\"cols\":";
    out += std::to_string(metrics_.cols);
    out += ",\"rows\":";
    out += std::to_string(metrics_.rows);
    out += "}}}";
    emit(view.plugin, out);
}

void FrameHost::emit_refresh(const MediaView& view) const {
    emit(view.plugin, "{\"jsonrpc\":\"2.0\",\"method\":\"media/refresh\",\"params\":{\"view\":\"" + json_escape(view.id) + "\"}}");
}

void FrameHost::emit_credit(const MediaView& view) const {
    emit(view.plugin, "{\"jsonrpc\":\"2.0\",\"method\":\"media/credit\",\"params\":{\"view\":\"" + json_escape(view.id) + "\"}}");
}

void FrameHost::emit_activity(const MediaView& view, MediaActivity activity) const {
    std::string out = "{\"jsonrpc\":\"2.0\",\"method\":\"media/activity\",\"params\":{\"view\":\"";
    out += json_escape(view.id);
    out += "\",\"activity\":\"";
    out += media_activity_name(activity);
    out += "\"}}";
    emit(view.plugin, out);
}

void FrameHost::emit_close(const MediaView& view, std::string_view reason) const {
    emit(view.plugin, media_close_line(view.id, reason));
}

MediaCaps FrameHost::compute_caps() const {
    MediaCaps caps;
    caps.remote = cfg_.remote || cfg_.tmux;
    caps.graphics_kitty = cfg_.terminal_graphics && probe_ == ProbeState::Kitty;
    /* PNG passthrough is the only transport: shm and raw are protocol-shape
     * constants, always false, never computed. */
    caps.png = caps.graphics_kitty;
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
    return v && !v->instances.empty() ? v->instances[0]->tag : nullptr;
}

const void* FrameHost::block_tag(std::string_view view, int index) {
    MediaView* v = find(view);
    if (!v || index < 0 || index > 255) return nullptr;
    while ((int)v->instances.size() <= index) {
        auto inst = std::make_unique<MediaInstance>();
        inst->tag = inst.get();
        inst->placement_id = (int)v->instances.size() + 1;
        v->instances.push_back(std::move(inst));
    }
    return v->instances[(size_t)index]->tag;
}

void FrameHost::forget_placements(MediaView& view) {
    for (auto& inst : view.instances) {
        inst->placed = false;
        inst->placement.valid = false;
    }
}

/* The view-level rects follow one block: the focused one when there is one,
 * else the visible block with the largest on-screen area, else the first. */
void FrameHost::refresh_primary(MediaView& view) {
    MediaInstance* best = nullptr;
    if (view.focused && view.focused_instance >= 0 && view.focused_instance < (int)view.instances.size()) {
        best = view.instances[(size_t)view.focused_instance].get();
    }
    if (best == nullptr || !best->visible) {
        best = nullptr;
        for (auto& inst : view.instances) {
            if (!inst->visible) continue;
            if (best == nullptr || inst->visible_rect.w * inst->visible_rect.h > best->visible_rect.w * best->visible_rect.h)
                best = inst.get();
        }
    }
    if (best == nullptr && !view.instances.empty()) best = view.instances[0].get();
    view.visible = false;
    view.abs_rect = {};
    view.visible_rect = {};
    if (best == nullptr) return;
    view.visible = best->visible;
    view.abs_rect = best->abs_rect;
    view.visible_rect = best->visible_rect;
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
        for (auto& inst : v.instances) {
            const MediaGeometryEntry* entry = geometry.find(inst->tag);
            if (!entry) {
                inst->visible = false;
                inst->abs_rect = {};
                inst->visible_rect = {};
            } else {
                inst->abs_rect = entry->abs_rect;
                inst->visible_rect = entry->abs_rect.intersect(entry->clip);
                inst->visible = inst->visible_rect.w > 0 && inst->visible_rect.h > 0;
            }
        }
        refresh_primary(v);
        if (v.visible) v.ever_visible = true;
        /* A view the transcript scrolled out of the viewport cannot keep the
         * focus: the app's focus mirror is drained from take_unfocused(). */
        if (v.focused && !v.visible) {
            set_view_focus(v, false);
            unfocused_.push_back(v.id);
        }
    }
}

bool FrameHost::open_view(std::string_view plugin, std::string_view view, std::string_view title, int cols, int rows,
                          std::string_view kind) {
    if (!valid_view_id(view)) {
        emit(std::string(plugin), media_close_line(view, "bad view id"));
        return false;
    }
    if (find_const(view)) {
        emit(std::string(plugin), media_close_line(view, "duplicate view"));
        return false;
    }
    if (views_.size() >= kMaxViews) {
        emit(std::string(plugin), media_close_line(view, "too many views"));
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
    auto inst = std::make_unique<MediaInstance>();
    inst->tag = inst.get();
    inst->placement_id = 1;
    v->instances.push_back(std::move(inst));
    views_.push_back(std::move(v));
    return true;
}

void FrameHost::layout_view(std::string_view view, int cols, int rows) {
    MediaView* v = find(view);
    if (!v) return;
    v->cols = std::max(1, cols);
    v->rows = std::max(1, rows);
}

void FrameHost::drop_view(std::string_view view, std::string_view reason) {
    if (const MediaView* v = find_const(view)) emit_close(*v, reason);
    close_view(view);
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
    if (!v) return;
    set_view_focus(*v, focused);
}

void FrameHost::set_view_focus(MediaView& v, bool focused) {
    if (v.focused == focused) return;
    v.focused = focused;
    v.repaint_dirty = true;
    emit(v.plugin, media_focus_line(v.id, focused));
}

std::vector<std::string> FrameHost::focus_view_by_tag(const void* tag) {
    if (!tag) return {};
    MediaView* hit = nullptr;
    int hit_index = -1;
    for (auto& up : views_) {
        for (size_t i = 0; i < up->instances.size(); i++) {
            if (up->instances[i]->tag == tag) {
                hit = up.get();
                hit_index = (int)i;
            }
        }
    }
    if (!hit) return {};
    std::vector<std::string> changed;
    for (auto& up : views_) {
        if (up.get() == hit || !up->focused) continue;
        set_view_focus(*up, false);
        changed.push_back(up->id);
    }
    hit->focused_instance = hit_index;
    if (!hit->focused) {
        set_view_focus(*hit, true);
    }
    refresh_primary(*hit);
    changed.push_back(hit->id);
    return changed;
}

std::vector<std::string> FrameHost::clear_focus() {
    std::vector<std::string> cleared;
    for (auto& up : views_) {
        if (!up->focused) continue;
        set_view_focus(*up, false);
        cleared.push_back(up->id);
    }
    return cleared;
}

const MediaView* FrameHost::focused_view() const {
    for (const auto& up : views_) {
        if (up->focused) return up.get();
    }
    return nullptr;
}

bool FrameHost::route_input(const InputEvent& e) {
    const MediaView* v = focused_view();
    if (v == nullptr || !v->visible) return false;
    const std::string line = media_input_event_line(v->id, v->visible_rect, e);
    if (line.empty()) return false;
    emit(v->plugin, line);
    return true;
}

std::vector<std::string> FrameHost::close_all_views(std::string_view reason) {
    std::vector<std::string> ids;
    for (auto& up : views_) {
        MediaView& v = *up;
        emit_close(v, reason);
        ids.push_back(v.id);
        if (v.image_present && std::find(pending_deletes_.begin(), pending_deletes_.end(), v.image_id) ==
                                   pending_deletes_.end())
            pending_deletes_.push_back(v.image_id);
        if (v.has_pending) closed_acks_.push_back({v.plugin, v.id, v.pending_frame, false, false});
    }
    views_.clear();
    return ids;
}

std::vector<std::string> FrameHost::take_unfocused() {
    std::vector<std::string> out = std::move(unfocused_);
    unfocused_.clear();
    return out;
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
        for (auto& inst : v.instances) {
            const Rect ir = inst->abs_rect.intersect(region);
            if (ir.w > 0 && ir.h > 0) inst->repaint_dirty = true;
        }
    }
}

bool FrameHost::compute_placement(const MediaInstance& inst, const MediaView& view, MediaPlacement& out) const {
    if (!inst.visible) return false;
    MediaPlacement p;
    p.cell_x = inst.visible_rect.x;
    p.cell_y = inst.visible_rect.y;
    p.cols = inst.visible_rect.w;
    p.rows = inst.visible_rect.h;
    const int left = inst.visible_rect.x - inst.abs_rect.x;
    const int top = inst.visible_rect.y - inst.abs_rect.y;
    const bool clipped = left > 0 || top > 0 || inst.visible_rect.w < inst.abs_rect.w ||
                         inst.visible_rect.h < inst.abs_rect.h;
    if (clipped && cw_ > 0 && ch_ > 0) {
        p.sx = left * cw_;
        p.sy = top * ch_;
        p.sw = inst.visible_rect.w * cw_;
        p.sh = inst.visible_rect.h * ch_;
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
    while (total + incoming_bytes > max_held_bytes_) {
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
    return total + incoming_bytes <= max_held_bytes_;
}

FrameIngestResult FrameHost::ingest_image(std::string_view view, uint64_t frame, ImageBuffer buffer, int cols,
                                          int rows) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;
    v->saw_frame = true;

    /* A frame for a terminal without graphics or a view that is not on screen
     * is dropped without holding bytes. */
    if (!cfg_.terminal_graphics || probe_ == ProbeState::None || (v->geometry_known && !v->visible)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        if (cfg_.terminal_graphics && probe_ != ProbeState::None) v->credit_withheld = true;
        /* Everything queued for republish is moot while off screen; the
         * resume asks again. */
        v->refresh_requested = false;
        return FrameIngestResult::DroppedHidden;
    }

    if (buffer.width <= 0 || buffer.height <= 0 || buffer.width > kMaxFrameDimension ||
        buffer.height > kMaxFrameDimension || cols <= 0 || rows <= 0) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
    }

    if (!valid_png_base64(buffer.base64)) {
        ack_queue_.push_back({v->plugin, v->id, frame, false, false});
        return FrameIngestResult::DroppedBadFormat;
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

FrameIngestResult FrameHost::reject_frame_transport(std::string_view view, uint64_t frame) {
    MediaView* v = find(view);
    if (!v) return FrameIngestResult::NoView;
    ack_queue_.push_back({v->plugin, v->id, frame, false, true});
    return FrameIngestResult::DroppedTransport;
}

FrameIngestResult FrameHost::ingest_png_frame(std::string_view view, uint64_t frame, std::string_view base64,
                                              int width, int height, int cols, int rows) {
    ImageBuffer buffer;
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
            const MediaActivity next = activity_of(v);
            if (next != v.activity) {
                v.activity = next;
                emit_activity(v, next);
                if (next == MediaActivity::Hidden) {
                    /* Everything this view had queued for republish is moot
                     * while it is off screen; resume asks again. */
                    v.refresh_requested = false;
                }
            }
            /* A block appeared for the view (or scrolled back into view): grant
             * back the credit withheld while it had none, then ask for a
             * republish of the frame the producer already sent (tg resets
             * `shown`, so the same frame number comes again). This is the
             * geometry edge, not the activity edge: a view with no block yet
             * keeps the visible activity so tg renders it for a snapshot, and
             * still needs the credit and the republish once a block shows it. */
            if (v.visible && !v.was_visible) {
                if (v.credit_withheld) {
                    emit_credit(v);
                    v.credit_withheld = false;
                }
                if ((v.has_shown || v.saw_frame) && !v.refresh_requested) {
                    emit_refresh(v);
                    v.refresh_requested = true;
                }
            }
            v.was_visible = v.visible;
        }
    }

    const bool metrics_changed = had_metrics && (metrics.cols != old_metrics.cols || metrics.rows != old_metrics.rows ||
                                                 cw_ != old_cw || ch_ != old_ch);
    const bool resized = metrics_changed && caps_.graphics_kitty;
    if (resized) {
        for (const auto& up : views_) {
            if (up->ready_sent) emit_resize(*up);
        }
    }

    if (replay_pending_) {
        replay_pending_ = false;
        for (auto& up : views_) {
            MediaView& v = *up;
            /* A view hidden at the resume gets nothing now: everything queued
             * for republish is moot while off screen, and becoming visible
             * asks again (the activity transition or plan()). */
            if (!v.ready_sent || !caps_.graphics_kitty || !v.visible) continue;
            /* tg's `shown` went with the screen the resume replaced: ask for a
             * republish (the terminal geometry rides along in media/resize,
             * already sent above when it changed) and note it is owed so
             * plan() does not ask twice. */
            if (!resized) emit_resize(v);
            emit_refresh(v);
            v.refresh_requested = true;
        }
    }

    /* fps: frames transmitted per second per view, logged under --log debug
     * through the transport's debug sink. */
    for (auto& up : views_) {
        MediaView& v = *up;
        if (!v.ready_sent || !caps_.graphics_kitty) continue;
        if (!v.fps_open) {
            v.fps_open = true;
            v.fps_window_ms = now_ms;
            v.fps_frames = 0;
            continue;
        }
        if (now_ms < v.fps_window_ms || now_ms - v.fps_window_ms < 1000) continue;
        const uint64_t span = now_ms - v.fps_window_ms;
        if (v.fps_frames > 0) {
            char line[192];
            std::snprintf(line, sizeof(line), "media view %s: %d frames in %llu ms (%.1f fps), activity %s", v.id.c_str(),
                          v.fps_frames, (unsigned long long)span, (double)v.fps_frames * 1000.0 / (double)span,
                          media_activity_name(v.activity));
            transport_.log(line);
        }
        v.fps_window_ms = now_ms;
        v.fps_frames = 0;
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
                forget_placements(v);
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
            forget_placements(v);
            v.state = MediaViewState::Hidden;
            continue;
        }

        if (!v.visible) {
            if (v.has_pending) {
                ack_queue_.push_back({v.plugin, v.id, v.pending_frame, false, false});
                v.has_pending = false;
                v.pending = ImageBuffer{};
                v.pending_frame = 0;
                v.credit_withheld = true;
            }
            v.refresh_requested = false;
            forget_placements(v);
            v.state = MediaViewState::Hidden;
            continue;
        }

        bool transmitted_now = false;
        if (v.has_pending) {
            if (v.image_present) {
                writer.text(delete_image(v.image_id));
                v.image_present = false;
                forget_placements(v);
            }
            const ImageBuffer& next = v.pending;
            writer.text(transmit_png(v.image_id, next.base64));
            v.image_present = true;
            transmitted_now = true;
            v.placed = std::move(v.pending);
            v.pending = ImageBuffer{};
            v.placed_seq = ++seq_;
            v.has_pending = false;
            const uint64_t placed_frame = v.pending_frame;
            v.pending_frame = 0;
            ack_queue_.push_back({v.plugin, v.id, placed_frame, true, true});
            v.has_shown = true;
            v.credit_withheld = false;
            v.refresh_requested = false;
            v.repaint_dirty = true;
        } else if (!v.image_present && !v.placed.empty()) {
            writer.text(delete_image(v.image_id));
            const ImageBuffer& kept = v.placed;
            writer.text(transmit_png(v.image_id, kept.base64));
            v.image_present = true;
            transmitted_now = true;
            v.repaint_dirty = true;
        } else if (!v.image_present && v.placed.empty() && (v.generation > 0 || v.saw_frame) && !v.has_pending &&
                   !v.refresh_requested) {
            emit_refresh(v);
            v.refresh_requested = true;
        }

        if (v.image_present) {
            bool any_live = false;
            for (auto& inst : v.instances) {
                MediaPlacement p;
                if (!compute_placement(*inst, v, p)) {
                    /* Off screen: take its placement down, keep the image for
                     * the blocks that are still visible. */
                    if (inst->placed) {
                        writer.text(delete_placement(v.image_id, inst->placement_id));
                        inst->placed = false;
                        inst->placement.valid = false;
                    }
                    inst->repaint_dirty = false;
                    continue;
                }
                if (transmitted_now || !inst->placed || !(p == inst->placement) || inst->repaint_dirty) {
                    writer.to(p.cell_y, p.cell_x);
                    writer.text(place(v.image_id, inst->placement_id, p.cols, p.rows, p.sx, p.sy, p.sw, p.sh));
                    inst->placement = p;
                    inst->placed = true;
                }
                inst->repaint_dirty = false;
                any_live = true;
            }
            v.repaint_dirty = false;
            v.state = any_live ? MediaViewState::Live : MediaViewState::Hidden;
        } else {
            forget_placements(v);
        }
        if (transmitted_now) v.fps_frames++;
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

bool FrameHost::forget_images() {
    bool any = false;
    for (auto& up : views_) {
        if (up->image_present) any = true;
        up->image_present = false;
        forget_placements(*up);
    }
    return any;
}

bool FrameHost::has_terminal_images() const {
    for (const auto& up : views_) {
        if (up->image_present) return true;
    }
    return false;
}

void FrameHost::reenter(Writer& writer) {
    /* The alt screen we drew on is gone, so whatever it held went with it. */
    const bool had_images = forget_images();
    if (views_.empty()) return;  // dormant: no APC bytes, no notifications
    if (had_images) writer.text(::tui::delete_all());
    /* The plugin notifications (media/resize then media/refresh) go out from
     * pump(), after its resize check, so a terminal resized while the resume
     * was pending gets the new geometry and no stale resize, and a view hidden
     * at the resume is skipped rather than marked refreshed. */
    replay_pending_ = true;
}

FrameHostOverlay::FrameHostOverlay(FrameHost& host, const MediaGeometrySet& geometry, const Theme& theme)
    : host_(host), geometry_(&geometry), theme_(&theme) {
    for (const MediaGeometryEntry& entry : geometry.entries) {
        const Rect visible = entry.abs_rect.intersect(entry.clip);
        if (entry.tag && visible.w > 0 && visible.h > 0) view_rects_.push_back(visible);
    }
}

FrameHostOverlay::FrameHostOverlay(FrameHost& host) : host_(host) {}

void FrameHostOverlay::emit(Writer& writer) {
    if (geometry_ && theme_) host_.plan(writer, *geometry_, *theme_);
}

void FrameHostOverlay::delete_all(Writer& writer) {
    /* Only a terminal that was told about an image needs to be told the image
     * is gone; an empty host emits no APC bytes at all. */
    if (host_.forget_images()) writer.text(::tui::delete_all());
}

void FrameHostOverlay::reenter(Writer& writer) { host_.reenter(writer); }

void FrameHostOverlay::cells_written(const std::vector<Rect>& written) {
    for (const Rect& rect : written) host_.mark_repaint(rect);
}

}  // namespace tui
