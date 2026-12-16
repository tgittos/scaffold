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

void Root::resize(Size s) {
    if (s == size_) return;
    size_ = s;
    tree_.set_terminal_size(s);
    if (options_.mode == Mode::Inline) inline_.on_resize(s);
    else if (entered_) fullscreen_.enter();
    needs_frame_ = true;
}

std::optional<int64_t> Root::next_deadline() const {
    std::optional<int64_t> a = sched_.next_deadline(), b = decoder_.deadline();
    if (a && b) return std::min(*a, *b);
    return a ? a : b;
}

namespace {

/* The signal the terminal driver sends for this key under ISIG, 0 if none.
 * Such a key reaches the decoder only when the terminal encodes it as CSI u. */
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

}  // namespace

void Root::dispatch_events() {
    /* Re-render between events so each handler sees the state the previous
     * event produced (one read often carries several keys). */
    const std::vector<InputEvent> events = decoder_.take();
    for (size_t i = 0; i < events.size(); i++) {
        if (const int sig = signal_for(events[i])) {
            raise(sig);
            continue;
        }
        tree_.dispatch(events[i]);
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
    if (!changed && !needs_frame_) return;
    frame();
    needs_frame_ = false;
    tree_.flush_effects();
}

CellBuffer Root::commit_statics(int width) {
    std::vector<Instance*> statics;
    collect_statics(tree_.root_instance(), statics);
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
    paint(tree_.root_instance(), options_.theme, live);
    const std::optional<Point> cursor = find_cursor(tree_.root_instance());
    const CellBuffer committed = commit_statics(size_.w);

    if (full) {
        if (!entered_) fullscreen_.enter();
        entered_ = true;
        fullscreen_.frame(live, cursor);
    } else {
        entered_ = true;
        inline_.frame(committed.height() > 0 ? &committed : nullptr, live, cursor);
    }
}

}  // namespace tui
