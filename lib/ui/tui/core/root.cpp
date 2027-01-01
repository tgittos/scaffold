#include "root.hpp"

#include <chrono>
#include <csignal>

#include "../render/painter.hpp"
#include "../testing.hpp"

namespace tui {

namespace {

Clock default_clock() {
    return [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };
}

}  // namespace

Root::Root(Backend& backend, RootOptions options)
    : backend_(backend),
      options_(std::move(options)),
      sched_(options_.clock ? options_.clock : default_clock()),
      tree_(sched_, options_.theme, backend.size()),
      inline_(backend),
      fullscreen_(backend),
      size_(backend.size()) {}

Root::~Root() {
    if (options_.mode == Mode::Fullscreen) {
        if (entered_) fullscreen_.leave();
    } else if (entered_) {
        inline_.teardown();
    }
}

void Root::render(Element e) {
    tree_.set_root(std::move(e));
    needs_frame_ = true;
}

void Root::set_media_host(FrameHost* host) {
    media_ = host;
    if (media_overlay_) fullscreen_.set_overlay(nullptr);
    media_overlay_.reset();
    if (host) {
        media_overlay_ = std::make_unique<FrameHostOverlay>(*host);
        fullscreen_.set_overlay(media_overlay_.get());
        /* Terminal replies (the kitty probe) go to the frame host. */
        reply_sink_ = [host](const InputEvent& reply) {
            if (const auto* apc = std::get_if<ApcEvent>(&reply)) host->on_apc(*apc);
            else if (const auto* da1 = std::get_if<Da1Event>(&reply)) host->on_da1(*da1);
        };
    }
    needs_frame_ = true;
}

void Root::resize(Size s) {
    if (s == size_) return;
    size_ = s;
    tree_.set_terminal_size(s);
    if (options_.mode == Mode::Inline) inline_.on_resize(s);
    else if (entered_) fullscreen_.clear();
    needs_frame_ = true;
}

std::optional<int64_t> Root::next_deadline() const {
    std::optional<int64_t> a = sched_.next_deadline(), b = decoder_.deadline();
    if (media_) {
        if (const std::optional<uint64_t> due = media_->next_deadline_ms()) {
            const int64_t at = static_cast<int64_t>(*due);
            a = a ? std::min(*a, at) : at;
        }
    }
    if (a && b) return std::min(*a, *b);
    return a ? a : b;
}

namespace {

/* The signal the terminal driver sends for this key under ISIG, 0 if none.
 * Such a key reaches the decoder only when the terminal encodes it as CSI u
 * or modifyOtherKeys. */
int signal_for(const InputEvent& e) {
    const KeyEvent* k = std::get_if<KeyEvent>(&e);
    if (k == nullptr || k->code != KeyCode::Char || !k->mods.ctrl || k->mods.alt || k->mods.shift) return 0;
    switch (k->ch) {
        case U'c': return SIGINT;
        case U'z': return SIGTSTP;
        case U'\\': return SIGQUIT;
        default: return 0;
    }
}

std::string base64(std::string_view in) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const size_t n = std::min<size_t>(3, in.size() - i);
        uint32_t v = 0;
        for (size_t k = 0; k < 3; k++) v = v << 8 | (k < n ? static_cast<unsigned char>(in[i + k]) : 0);
        for (size_t k = 0; k < 4; k++) out += k <= n ? kAlphabet[v >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}

/* The selection as (first, last) cells in reading order. */
std::pair<Point, Point> ordered(std::pair<Point, Point> s) {
    const auto before = [](Point a, Point b) { return a.y < b.y || (a.y == b.y && a.x <= b.x); };
    return before(s.first, s.second) ? s : std::pair{s.second, s.first};
}

template <typename F>
void for_each_selected(const CellBuffer& b, std::pair<Point, Point> sel, F f) {
    const auto [from, to] = ordered(sel);
    for (int y = std::max(0, from.y); y <= to.y && y < b.height(); y++) {
        const int x0 = y == from.y ? from.x : 0, x1 = y == to.y ? to.x : b.width() - 1;
        for (int x = std::max(0, x0); x <= x1 && x < b.width(); x++) f(x, y);
    }
}

std::string selected_text(const CellBuffer& b, std::pair<Point, Point> sel) {
    std::string out, row;
    int y = -1;
    const auto flush = [&] {
        row.erase(row.find_last_not_of(' ') + 1);
        out += row;
        row.clear();
    };
    for_each_selected(b, sel, [&](int x, int cy) {
        if (cy != y) {
            if (y >= 0) {
                flush();
                out += '\n';
            }
            y = cy;
        }
        if (!b.at(x, cy).wide_cont) row += b.at(x, cy).cluster;
    });
    flush();
    return out;
}

void copy_to_clipboard(Backend& backend, const std::string& text) {
    backend.write("\x1b]52;c;" + base64(text) + "\x07");
}

/* The view tag whose visible rect (abs_rect ∩ clip) contains `at`, from the
 * geometry the painter collected this frame; nullptr when none. */
const void* media_tag_at(const MediaGeometrySet& geometry, Point at) {
    for (auto it = geometry.entries.rbegin(); it != geometry.entries.rend(); ++it) {
        if (it->tag == nullptr) continue;
        const Rect visible = it->abs_rect.intersect(it->clip);
        if (visible.contains(at)) return it->tag;
    }
    return nullptr;
}

}  // namespace

bool Root::select(const InputEvent& e) {
    if (options_.mode != Mode::Fullscreen) return false;
    /* Media blocks come first: a press on one focuses it instead of starting
     * a text selection, a press elsewhere drops the focus, and Esc drops it
     * too (Phase 3: focus and unfocus are the only media interactions).
     * dispatch_events() offers Esc to the tree first, so an open list,
     * Confirm or completion popup dismisses itself before the focus goes. */
    if (media_) {
        if (const KeyEvent* k = std::get_if<KeyEvent>(&e); k != nullptr && k->code == KeyCode::Escape) {
            const std::vector<std::string> cleared = media_->clear_focus();
            if (cleared.empty()) return false;
            for (const std::string& id : cleared)
                if (media_focus_) media_focus_(id, false);
            needs_frame_ = true;
            return true;
        }
    }
    const MouseEvent* m = std::get_if<MouseEvent>(&e);
    if (m == nullptr || m->kind == MouseEvent::WheelUp || m->kind == MouseEvent::WheelDown ||
        m->kind == MouseEvent::Press) {
        if (sel_ && !std::holds_alternative<FocusEvent>(e)) {
            sel_.reset();
            needs_frame_ = true;
        }
        if (m && m->kind == MouseEvent::Press) {
            if (m->button == 0 && media_) {
                if (const void* tag = media_tag_at(media_geometry_, m->at)) {
                    /* Every view whose focus moved is reported, so the app's
                     * copy of the focus flag never goes stale. */
                    const std::vector<std::string> changed = media_->focus_view_by_tag(tag);
                    if (!changed.empty()) {
                        press_.reset();
                        for (size_t i = 0; i + 1 < changed.size(); i++)
                            if (media_focus_) media_focus_(changed[i], false);
                        if (media_focus_) media_focus_(changed.back(), true);
                        needs_frame_ = true;
                        return true;
                    }
                }
                const std::vector<std::string> cleared = media_->clear_focus();
                for (const std::string& id : cleared)
                    if (media_focus_) media_focus_(id, false);
                if (!cleared.empty()) needs_frame_ = true;
            }
            press_ = m->button == 0 ? std::optional(m->at) : std::nullopt;
        }
        return false;
    }
    if (m->kind == MouseEvent::Move) {
        if (!press_) return false;
        sel_ = {*press_, m->at};
        needs_frame_ = true;
        return true;
    }
    press_.reset();
    if (!sel_) return false;
    copy_to_clipboard(backend_, selected_text(painted_, *sel_));
    return true;
}

void Root::dispatch_events() {
    /* Re-render between events so each handler sees the state the previous
     * event produced (one read often carries several keys). */
    const std::vector<InputEvent> events = decoder_.take();
    for (size_t i = 0; i < events.size(); i++) {
        /* Terminal replies are never keys: they go to the sink, and only a
         * kitty-graphics ('G'-prefixed) APC is a reply worth reporting. */
        if (const ApcEvent* apc = std::get_if<ApcEvent>(&events[i])) {
            if (!apc->payload.empty() && apc->payload.front() == 'G' && reply_sink_) {
                reply_sink_(events[i]);
                if (media_) needs_frame_ = true;
            }
            continue;
        }
        if (std::holds_alternative<Da1Event>(events[i])) {
            if (reply_sink_) {
                reply_sink_(events[i]);
                if (media_) needs_frame_ = true;
            }
            continue;
        }
        if (const int sig = signal_for(events[i])) {
            raise(sig);
            continue;
        }
        /* Escape is the tree's first: an open list, Confirm or completion
         * popup binds it to its dismiss action, and only when nothing there
         * consumed it does select() drop the media focus. Every other event
         * goes to the media layer first: while a view is focused, a key (not
         * one reserved for the prompt: Ctrl+C/Z/\\ go to raise() above, and a
         * chord the keymap binds in "global", like tab), a paste or a mouse
         * event inside the view's visible rect becomes a media/input
         * notification; then select() (a press on a block focuses it instead
         * of starting a text selection) and the tree. */
        const KeyEvent* key = std::get_if<KeyEvent>(&events[i]);
        const bool escape = key != nullptr && key->code == KeyCode::Escape;
        if (escape && media_) {
            if (!tree_.dispatch(events[i])) select(events[i]);
        } else if (media_ && !(key != nullptr && tree_.keymap().lookup("global", *key)) &&
                   media_->route_input(events[i])) {
            /* the focused media view consumed it */
        } else if (!select(events[i])) {
            tree_.dispatch(events[i]);
        }
        if (i + 1 < events.size()) {
            sched_.drain();
            if (tree_.render()) needs_frame_ = true;
        }
    }
}

void Root::feed_input(std::string_view bytes) {
    decoder_.feed(bytes, sched_.now());
    dispatch_events();
}

void Root::redraw() {
    if (options_.mode == Mode::Fullscreen && entered_) fullscreen_.enter();
    needs_frame_ = true;
}

void Root::pump() {
    resize(backend_.size());
    decoder_.tick(sched_.now());
    dispatch_events();
    /* Timers first: state they post is drained into this same frame. */
    sched_.run_due();
    sched_.drain();
    const bool changed = tree_.render();
    /* The capability probe deadline runs on our clock, not on an event. */
    const bool probe_due = media_ != nullptr && media_->probe_state() == ProbeState::Pending;
    if (!changed && !needs_frame_ && !probe_due) return;
    frame();
    needs_frame_ = false;
    tree_.flush_effects();
}

CellBuffer Root::commit_statics(int width) {
    const std::vector<Instance*>& statics = tree_.statics();
    std::vector<CellBuffer> parts;
    int height = 0;
    for (Instance* s : statics) {
        const auto& desc = std::get<StaticDesc>(s->element->props);
        for (size_t i = s->static_committed; i < desc.count; i++) {
            parts.push_back(render_to_cells(desc.render_item(i), width, 0, options_.theme));
            height += parts.back().height();
        }
        s->static_committed = desc.count;
    }
    CellBuffer out(width, height);
    int y = 0;
    for (const CellBuffer& p : parts) {
        for (int r = 0; r < p.height(); r++, y++) {
            for (int x = 0; x < width && x < p.width(); x++) out.at(x, y) = p.at(x, r);
        }
    }
    return out;
}

void Root::frame() {
    const bool full = options_.mode == Mode::Fullscreen;
    LayoutNode& layout_root = tree_.layout_root();
    tree_.layout(size_.w, full ? std::optional<int>(size_.h) : std::nullopt);
    CellBuffer live(size_.w, full ? size_.h : layout_root.rect.h);
    media_geometry_.clear();
    paint(tree_.root_instance(), options_.theme, live, media_ ? &media_geometry_ : nullptr);
    const std::optional<Point> cursor = tree_.cursor_point();
    const CellBuffer committed = commit_statics(size_.w);

    if (full) {
        if (!entered_) fullscreen_.enter();
        entered_ = true;
        painted_ = live;
        if (sel_) {
            for_each_selected(live, *sel_, [&](int x, int y) { live.at(x, y).style.inverse = !live.at(x, y).style.inverse; });
        }
        if (media_) {
            /* Probe, caps and notifications first, so the overlay places
             * against this frame's geometry; the acks go out only after the
             * frame (with its placements) reached the terminal. */
            media_->pump(static_cast<uint64_t>(sched_.now()), media_geometry_, options_.theme, metrics());
            /* A view scrolled out of the transcript lost its focus with the
             * geometry: keep the app's focus mirror in step. */
            for (const std::string& id : media_->take_unfocused())
                if (media_focus_) media_focus_(id, false);
            FrameHostOverlay overlay(*media_, media_geometry_, options_.theme);
            fullscreen_.frame(live, cursor, &overlay);
            media_->flush_acks();
        } else {
            fullscreen_.frame(live, cursor);
        }
    } else {
        entered_ = true;
        inline_.frame(committed.height() > 0 ? &committed : nullptr, live, cursor);
    }
}

}  // namespace tui
