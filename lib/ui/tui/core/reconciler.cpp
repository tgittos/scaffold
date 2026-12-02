#include <algorithm>

#include "../text/ansi.hpp"
#include "../text/text.hpp"
#include "hooks.hpp"

namespace tui {

namespace {

void append_text(const Node& n, std::string& out) {
    out += n.text;
    for (const Element& c : n.children) {
        if (c) append_text(*c, out);
    }
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (true) {
        const size_t nl = s.find('\n', start);
        lines.push_back(s.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
        if (nl == std::string::npos) return lines;
        start = nl + 1;
    }
}

Size measure_text(const Node& n, int width) {
    std::string content;
    append_text(n, content);
    const TextWrap mode = std::get<TextProps>(n.props).wrap;
    std::vector<std::string> lines;
    if (mode == TextWrap::Wrap || mode == TextWrap::Hard) {
        lines = wrap(content, std::max(1, width), mode == TextWrap::Hard ? Wrap::Hard : Wrap::Word);
    } else {
        lines = split_lines(content);
    }
    /* Width as painted: ingest expands tabs, which wrap counts as one cell. */
    int w = 0;
    for (const std::string& l : lines) {
        Style state;
        int lw = 0;
        for (const Span& s : ingest_ansi(l, state)) lw += cell_width(s.text);
        w = std::max(w, lw);
    }
    if (mode != TextWrap::Wrap && mode != TextWrap::Hard) w = std::min(w, std::max(0, width));
    return {w, static_cast<int>(lines.size())};
}

bool same_type(const Instance& i, const Node& e) {
    if (i.kind != e.kind) return false;
    return e.kind != NodeKind::Component || i.fn == std::get<ComponentDesc>(e.props).fn;
}

size_t count(const Instance& i) {
    size_t n = 1;
    for (const auto& c : i.children) n += count(*c);
    return n;
}

void collect_hosts(Instance& inst, std::vector<LayoutNode*>& out) {
    for (auto& c : inst.children) {
        if (c->kind == NodeKind::Box) {
            c->layout.children.clear();
            collect_hosts(*c, c->layout.children);
            out.push_back(&c->layout);
        } else if (c->kind == NodeKind::Text) {
            out.push_back(&c->layout);
        } else if (c->kind != NodeKind::Static) {
            collect_hosts(*c, out);
        }
    }
}

Instance* first_host(Instance& inst) {
    if (inst.kind == NodeKind::Box || inst.kind == NodeKind::Text) return &inst;
    for (auto& c : inst.children) {
        if (Instance* h = first_host(*c)) return h;
    }
    return nullptr;
}

}  // namespace

/* --- Hooks --- */

void Hooks::finish() {
    if (inst_.rendered && index_ != inst_.hooks.size()) order_violation();
    inst_.rendered = true;
}

void Hooks::order_violation() {
    std::fprintf(stderr, "tui: hook order changed between renders of a component\n");
    std::abort();
}

void Hooks::mark_dirty(Tree& t, Instance* inst) { t.mark_dirty(inst); }
Scheduler& Hooks::scheduler(Tree& t) { return t.sched_; }

void Hooks::use_effect(std::function<std::function<void()>()> fn, Deps deps) {
    auto& s = slot<EffectSlot>([] { return std::make_unique<EffectSlot>(); });
    if (!s.ran || !(s.deps == deps)) {
        s.fn = std::move(fn);
        s.deps = std::move(deps);
        s.pending = true;
        s.ran = true;
    }
}

void Hooks::use_interval(int ms, std::function<void()> fn) {
    using Holder = std::shared_ptr<std::function<void()>>;
    Holder& latest = use_ref<Holder>(std::make_shared<std::function<void()>>());
    *latest = std::move(fn);
    Scheduler* sched = &tree_.sched_;
    Holder cb = latest;
    use_effect(
        [sched, ms, cb]() -> std::function<void()> {
            if (ms <= 0) return nullptr;
            const int id = sched->add_timer(ms, [cb] { (*cb)(); });
            return [sched, id] { sched->remove_timer(id); };
        },
        Deps::of(ms));
}

const Theme& Hooks::use_theme() { return tree_.theme_; }
Size Hooks::use_terminal_size() { return tree_.size_; }

Rect Hooks::use_layout_rect() {
    Instance* h = first_host(inst_);
    inst_.watched_rect = h ? h->layout.rect : Rect{};
    return *inst_.watched_rect;
}

void Hooks::attach_consumer(Instance* provider) {
    if (std::find(provider->consumers.begin(), provider->consumers.end(), &inst_) == provider->consumers.end()) {
        provider->consumers.push_back(&inst_);
        inst_.providers_read.push_back(provider);
    }
}

void Hooks::notify_consumers() {
    for (Instance* c : inst_.consumers) tree_.mark_dirty(c);
}

/* --- Tree --- */

Tree::Tree(Scheduler& sched, const Theme& theme, Size terminal)
    : sched_(sched), theme_(theme), size_(terminal), root_(std::make_unique<Instance>()) {
    layout_root_.style.direction = FlexDirection::Column;
    layout_root_.style.align_items = Align::Start;
}

Tree::~Tree() { unmount(root_.get()); }

void Tree::set_root(Element e) {
    pending_root_ = std::move(e);
    root_changed_ = true;
}

bool Tree::render() {
    changed_ = false;
    if (root_changed_) {
        root_changed_ = false;
        reconcile_children(root_.get(), {pending_root_});
        changed_ = true;
    }
    render_dirty(root_.get());
    rebuild_layout();
    return changed_;
}

void Tree::flush_effects() { flush(root_.get()); }

void Tree::flush(Instance* inst) {
    for (auto& c : inst->children) flush(c.get());
    for (auto& h : inst->hooks) h->flush();
}

void Tree::set_terminal_size(Size s) {
    if (s == size_) return;
    size_ = s;
    mark_all_dirty(root_.get());
}

void Tree::set_theme(const Theme& t) {
    theme_ = t;
    mark_all_dirty(root_.get());
}

size_t Tree::mounted_count() const { return count(*root_) - 1; }

void Tree::mark_dirty(Instance* inst) {
    inst->dirty = true;
    changed_ = true;
}

void Tree::mark_all_dirty(Instance* inst) {
    if (inst->kind == NodeKind::Component) mark_dirty(inst);
    for (auto& c : inst->children) mark_all_dirty(c.get());
}

void Tree::layout(int width, std::optional<int> height) {
    /* ponytail: bounded passes stop a component whose size feeds back on
     * itself; it paints with the last pass's value. */
    for (int pass = 0; pass < 4; pass++) {
        compute_layout(layout_root_, width, height);
        if (!mark_moved(root_.get())) return;
        render();
    }
    compute_layout(layout_root_, width, height);
}

bool Tree::mark_moved(Instance* inst) {
    bool any = false;
    if (inst->watched_rect) {
        Instance* h = first_host(*inst);
        if ((h ? h->layout.rect : Rect{}) != *inst->watched_rect) {
            mark_dirty(inst);
            any = true;
        }
    }
    for (auto& c : inst->children) any |= mark_moved(c.get());
    return any;
}

bool Tree::render_dirty(Instance* inst) {
    bool any = false;
    if (inst->kind == NodeKind::Component && inst->dirty) {
        render_component(inst);
        any = true;
    }
    for (size_t i = 0; i < inst->children.size(); i++) any |= render_dirty(inst->children[i].get());
    return any;
}

void Tree::reconcile_children(Instance* parent, const std::vector<Element>& elements) {
    std::vector<std::unique_ptr<Instance>> old = std::move(parent->children);
    parent->children.clear();
    std::vector<size_t> unkeyed;
    for (size_t j = 0; j < old.size(); j++) {
        if (old[j]->key.empty()) unkeyed.push_back(j);
    }

    /* Unkeyed children match by their index in the element list, nulls
     * included, so `cond ? X : nullptr` keeps its siblings' state. */
    for (size_t index = 0; index < elements.size(); index++) {
        const Element& e = elements[index];
        if (!e) continue;
        std::unique_ptr<Instance> inst;
        if (!e->key.empty()) {
            for (auto& o : old) {
                if (o && o->key == e->key && same_type(*o, *e)) {
                    inst = std::move(o);
                    break;
                }
            }
        } else {
            for (size_t j : unkeyed) {
                if (old[j] && old[j]->slot == index && same_type(*old[j], *e)) {
                    inst = std::move(old[j]);
                    break;
                }
            }
        }
        if (inst) {
            inst->parent = parent;
            update(inst.get(), e);
        } else {
            inst = mount(e, parent);
        }
        inst->slot = index;
        parent->children.push_back(std::move(inst));
    }
    for (auto& o : old) {
        if (o) unmount(o.get());
    }
}

std::unique_ptr<Instance> Tree::mount(const Element& e, Instance* parent) {
    auto inst = std::make_unique<Instance>();
    inst->kind = e->kind;
    inst->key = e->key;
    inst->parent = parent;
    if (e->kind == NodeKind::Component) inst->fn = std::get<ComponentDesc>(e->props).fn;
    update(inst.get(), e);
    return inst;
}

void Tree::update(Instance* inst, const Element& e) {
    if (inst->element == e && !inst->dirty) return;
    if (e->kind == NodeKind::Component && inst->element && !inst->dirty) {
        /* Equal props: keep the element the component rendered with, since
         * closures from that render may still refer to its props. */
        const auto& next = std::get<ComponentDesc>(e->props);
        if (next.equal(std::get<ComponentDesc>(inst->element->props).props.get(), next.props.get())) return;
    }
    inst->element = e;
    changed_ = true;
    switch (e->kind) {
        case NodeKind::Box:
            inst->layout.style = to_layout(std::get<BoxProps>(e->props));
            reconcile_children(inst, e->children);
            break;
        case NodeKind::Text:
            inst->layout.measure = [inst](int w) { return measure_text(*inst->element, w); };
            break;
        case NodeKind::Fragment:
            reconcile_children(inst, e->children);
            break;
        case NodeKind::Static:
            break;
        case NodeKind::Component: {
            render_component(inst);
            break;
        }
    }
}

void Tree::render_component(Instance* inst) {
    inst->cursor.reset();
    inst->watched_rect.reset();
    Hooks h(*inst, *this);
    const auto& d = std::get<ComponentDesc>(inst->element->props);
    const Element out = d.render(d.fn, d.props.get(), h);
    h.finish();
    inst->dirty = false;
    changed_ = true;
    reconcile_children(inst, {out});
}

void Tree::unmount(Instance* inst) {
    for (auto& c : inst->children) unmount(c.get());
    for (auto it = inst->hooks.rbegin(); it != inst->hooks.rend(); ++it) (*it)->unmount();
    for (Instance* p : inst->providers_read) {
        std::erase(p->consumers, inst);
    }
    inst->providers_read.clear();
    *inst->alive = false;
}

void Tree::rebuild_layout() {
    layout_root_.children.clear();
    collect_hosts(*root_, layout_root_.children);
}

}  // namespace tui
