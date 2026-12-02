#include "root.hpp"

#include <chrono>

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

void Root::pump() {
    resize(backend_.size());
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
