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

Size measure_cached(Instance& inst, int width) {
    const Node* el = inst.element.get();
    for (const Instance::MeasureEntry& m : inst.measures) {
        if (m.element == el && m.width == width) return m.size;
    }
    const Size s = measure_text(*el, width);
    inst.measures[inst.measure_next] = {el, width, s};
    inst.measure_next = (inst.measure_next + 1) % 4;
    return s;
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

void collect_hosts(Instance& inst, std::vector<LayoutNode*>& out, std::vector<Instance*>& statics) {
    for (auto& c : inst.children) {
        if (c->kind == NodeKind::Box) {
            c->layout.children.clear();
            collect_hosts(*c, c->layout.children, statics);
            out.push_back(&c->layout);
        } else if (c->kind == NodeKind::Text) {
            out.push_back(&c->layout);
        } else if (c->kind == NodeKind::Static) {
            statics.push_back(c.get());
        } else {
            collect_hosts(*c, out, statics);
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

int64_t Hooks::now() const { return tree_.scheduler().now(); }

Rect Hooks::use_layout_rect() {
    Instance* h = first_host(inst_);
    inst_.watched_rect = h ? h->layout.rect : Rect{};
    if (!inst_.watched_listed) {
        inst_.watched_listed = true;
        tree_.watched_.push_back({&inst_, inst_.alive});
    }
    return *inst_.watched_rect;
}

std::function<int()> Hooks::use_content_height() {
    Instance* self = &inst_;
    return [self] {
        Instance* h = first_host(*self);
        return h ? content_height(h->layout) : 0;
    };
}

void Hooks::use_input(std::function<bool(const InputEvent&)> handler, bool active) {
    if (active) inst_.input_handlers.push_back(std::move(handler));
}

FocusState Hooks::use_focus(FocusOptions options) {
    const FocusId id = options.id;
    inst_.focusable = std::move(options);
    const std::optional<FocusId> current = tree_.focus_.current();
    return {current && *current == id, id};
}

FocusManager& Hooks::use_focus_manager() { return tree_.focus_; }

void Hooks::use_cursor(std::optional<Point> local) {
    inst_.cursor = local;
    if (local && !inst_.cursor_listed) {
        inst_.cursor_listed = true;
        tree_.cursors_.push_back({&inst_, inst_.alive});
    }
}

void Hooks::use_action(std::string context, std::function<bool(std::string_view)> handler) {
    inst_.action_handlers.emplace_back(std::move(context), std::move(handler));
}

void Hooks::use_focus_scope(bool active) { inst_.focus_scope = active; }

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
    keymap_.bind("global", "tab", "focus.next");
    keymap_.bind("global", "shift+tab", "focus.prev");
    focus_.set_on_change([this](const std::optional<FocusId>& before, const std::optional<FocusId>& after) {
        for (const auto* id : {&before, &after}) {
            if (!*id) continue;
            if (Instance* inst = live_owner(**id)) mark_dirty(inst);
        }
    });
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
    render_dirty();
    /* Focus moves mark the components involved dirty; settle in a few passes. */
    for (int pass = 0; pass < 4; pass++) {
        if (!focus_dirty_ && !changed_) break;
        const bool before = changed_;
        changed_ = false;
        if (focus_dirty_) {
            focus_dirty_ = false;
            sync_focus();
        }
        const bool focus_changed = changed_;
        changed_ = before || focus_changed;
        if (!focus_changed) break;
        render_dirty();
    }
    if (structure_changed_) {
        structure_changed_ = false;
        rebuild_layout();
    }
    return changed_;
}

void Tree::flush_effects() {
    size_t keep = 0;
    for (const Tracked& t : hooked_) {
        if (!*t.alive) continue;
        hooked_[keep++] = t;
    }
    hooked_.resize(keep);
    /* Listed children before parents: flush in that order. */
    for (const Tracked& t : hooked_) {
        for (auto& h : t.inst->hooks) h->flush();
    }
}

void Tree::set_terminal_size(Size s) {
    if (s == size_) return;
    size_ = s;
    mark_all_dirty(root_.get());
    std::vector<Instance*> all;
    all.push_back(root_.get());
    for (size_t i = 0; i < all.size(); i++) {
        for (auto& c : all[i]->children) all.push_back(c.get());
    }
    for (Instance* inst : all) inst->layout.gen = next_layout_gen();
    focus_dirty_ = true;
}

void Tree::set_theme(const Theme& t) {
    theme_ = t;
    mark_all_dirty(root_.get());
    focus_dirty_ = true;
}

size_t Tree::mounted_count() const { return count(*root_) - 1; }

void Tree::mark_dirty(Instance* inst) {
    inst->dirty = true;
    changed_ = true;
    if (inst->kind == NodeKind::Component && !inst->queued) {
        inst->queued = true;
        dirty_.push_back({inst, inst->alive});
    }
}

/* A subtree's layout inputs changed: bump its generation and every
 * ancestor's, so cached sizes, rects and paint bounds recompute. */
void Tree::invalidate(Instance* inst) {
    for (Instance* p = inst; p != nullptr; p = p->parent) p->layout.gen = next_layout_gen();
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
        if (!mark_moved()) return;
        render();
    }
    compute_layout(layout_root_, width, height);
}

bool Tree::mark_moved() {
    bool any = false;
    size_t keep = 0;
    for (const Tracked& t : watched_) {
        Instance* inst = t.inst;
        if (!*t.alive) continue;
        if (!inst->watched_rect) {
            inst->watched_listed = false;
            continue;
        }
        watched_[keep++] = t;
        Instance* h = first_host(*inst);
        if ((h ? h->layout.rect : Rect{}) != *inst->watched_rect) {
            mark_dirty(inst);
            any = true;
        }
    }
    watched_.resize(keep);
    return any;
}

bool Tree::render_dirty() {
    bool any = false;
    /* Rendering one component can mark another dirty; the loop picks it up. */
    for (size_t i = 0; i < dirty_.size(); i++) {
        const Tracked t = dirty_[i];
        if (!*t.alive) continue;
        t.inst->queued = false;
        if (!t.inst->dirty || t.inst->kind != NodeKind::Component) continue;
        render_component(t.inst);
        any = true;
    }
    dirty_.clear();
    return any;
}

std::optional<Point> Tree::cursor_point() {
    std::optional<Point> found;
    size_t keep = 0;
    for (const Tracked& t : cursors_) {
        Instance* inst = t.inst;
        if (!*t.alive) continue;
        if (!inst->cursor) {
            inst->cursor_listed = false;
            continue;
        }
        cursors_[keep++] = t;
        Instance* h = found ? nullptr : first_host(*inst);
        if (h) {
            const LayoutStyle& s = h->layout.style;
            found = Point{h->layout.rect.x + s.border.left + s.padding.left + inst->cursor->x,
                          h->layout.rect.y + s.border.top + s.padding.top + inst->cursor->y};
        }
    }
    cursors_.resize(keep);
    return found;
}

void Tree::reconcile_children(Instance* parent, const std::vector<Element>& elements) {
    std::vector<std::unique_ptr<Instance>> old = std::move(parent->children);
    parent->children.clear();
    parent->children.reserve(elements.size());
    std::vector<size_t> unkeyed;
    std::vector<size_t> keyed;
    for (size_t j = 0; j < old.size(); j++) {
        if (old[j]->key.empty()) unkeyed.push_back(j);
        else keyed.push_back(j);
    }
    /* Old children sit in element order, so their slots ascend: the unkeyed
     * ones match by walking both lists once. Keyed ones are few and scan. */
    size_t cursor = 0;
    size_t last_old = 0;
    bool any_matched = false;

    /* Unkeyed children match by their index in the element list, nulls
     * included, so `cond ? X : nullptr` keeps its siblings' state. */
    for (size_t index = 0; index < elements.size(); index++) {
        const Element& e = elements[index];
        if (!e) continue;
        std::unique_ptr<Instance> inst;
        size_t old_pos = 0;
        if (!e->key.empty()) {
            for (size_t j : keyed) {
                if (old[j] && old[j]->key == e->key && same_type(*old[j], *e)) {
                    inst = std::move(old[j]);
                    old_pos = j;
                    break;
                }
            }
        } else {
            while (cursor < unkeyed.size() && old[unkeyed[cursor]]->slot < index) cursor++;
            if (cursor < unkeyed.size() && old[unkeyed[cursor]]->slot == index) {
                if (same_type(*old[unkeyed[cursor]], *e)) {
                    inst = std::move(old[unkeyed[cursor]]);
                    old_pos = unkeyed[cursor];
                }
                cursor++;
            }
        }
        if (inst) {
            /* Keyed children can change order without mounting anything; the
             * layout tree and the Static list follow child order. */
            if (any_matched && old_pos < last_old) structure_changed_ = true;
            any_matched = true;
            last_old = old_pos;
            inst->parent = parent;
            update(inst.get(), e);
        } else {
            inst = mount(e, parent);
        }
        inst->slot = index;
        parent->children.push_back(std::move(inst));
    }
    for (auto& o : old) {
        if (o) {
            unmount(o.get());
            invalidate(parent);
            structure_changed_ = true;
            focus_dirty_ = true;
        }
    }
}

std::unique_ptr<Instance> Tree::mount(const Element& e, Instance* parent) {
    auto inst = std::make_unique<Instance>();
    inst->kind = e->kind;
    inst->key = e->key;
    inst->parent = parent;
    inst->layout.gen = next_layout_gen();
    structure_changed_ = true;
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
    if (inst->element != e) {
        for (Instance::MeasureEntry& m : inst->measures) m.element = nullptr;
        invalidate(inst);
    }
    inst->element = e;
    changed_ = true;
    switch (e->kind) {
        case NodeKind::Box:
            inst->layout.style = to_layout(std::get<BoxProps>(e->props));
            reconcile_children(inst, e->children);
            break;
        case NodeKind::Text:
            inst->layout.measure = [inst](int w) { return measure_cached(*inst, w); };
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
    const bool had_focus = (inst->focusable && inst->focusable->is_active) || inst->focus_scope;
    inst->cursor.reset();
    inst->watched_rect.reset();
    inst->input_handlers.clear();
    inst->action_handlers.clear();
    inst->focusable.reset();
    inst->focus_scope = false;
    Hooks h(*inst, *this);
    const auto& d = std::get<ComponentDesc>(inst->element->props);
    const Element out = d.render(d.fn, d.props.get(), h);
    h.finish();
    inst->dirty = false;
    changed_ = true;
    reconcile_children(inst, {out});
    if (had_focus || (inst->focusable && inst->focusable->is_active) || inst->focus_scope) focus_dirty_ = true;
    if (!inst->hooks.empty() && !inst->hooked_listed) {
        inst->hooked_listed = true;
        hooked_.push_back({inst, inst->alive});
    }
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

void Tree::collect_focus(Instance* inst, Instance* scope_owner,
                         std::vector<std::pair<Instance*, Instance*>>& focusables, std::vector<Instance*>& scopes) {
    if (inst->focus_scope) {
        scopes.push_back(inst);
        scope_owner = inst;
    }
    if (inst->focusable && inst->focusable->is_active) focusables.emplace_back(inst, scope_owner);
    for (auto& c : inst->children) collect_focus(c.get(), scope_owner, focusables, scopes);
}

void Tree::sync_focus() {
    std::vector<std::pair<Instance*, Instance*>> focusables;
    std::vector<Instance*> scopes;
    collect_focus(root_.get(), nullptr, focusables, scopes);

    /* Replace the owner map first: popping a scope or removing an entry
     * fires on_change, which must only see live instances. */
    std::map<FocusId, FocusOwner> owners;
    for (const auto& [inst, owner] : focusables) owners[inst->focusable->id] = {inst, inst->alive};
    std::vector<FocusId> gone;
    for (const auto& [id, owner] : focus_owners_) {
        if (!owners.contains(id)) gone.push_back(id);
    }
    focus_owners_ = std::move(owners);

    for (auto it = scopes_.begin(); it != scopes_.end();) {
        const bool present = *it->second.alive && std::find(scopes.begin(), scopes.end(), it->first) != scopes.end();
        if (present) {
            ++it;
            continue;
        }
        const int id = it->second.id;
        it = scopes_.erase(it);
        focus_.pop_scope(id);
    }
    for (Instance* s : scopes) {
        if (!scopes_.contains(s)) scopes_[s] = ScopeEntry{focus_.push_scope(), s->alive};
    }

    /* Remove vanished entries while the survivors still have their old order,
     * so focus moves to the next one, then renumber. */
    for (const FocusId& id : gone) focus_.remove(id);
    size_t order = 0;
    for (const auto& [inst, owner] : focusables) {
        const FocusOptions& o = *inst->focusable;
        focus_.add(o.id, order++, o.auto_focus, owner ? scopes_[owner].id : 0);
    }
    focus_.settle();
}

Instance* Tree::live_owner(const FocusId& id) {
    const auto it = focus_owners_.find(id);
    if (it == focus_owners_.end() || !*it->second.alive) return nullptr;
    return it->second.inst;
}

Instance* Tree::focused_instance() {
    const std::optional<FocusId> cur = focus_.current();
    return cur ? live_owner(*cur) : nullptr;
}

Instance* Tree::active_scope_owner() {
    const int active = focus_.active_scope();
    for (const auto& [inst, entry] : scopes_) {
        if (entry.id == active && *entry.alive) return inst;
    }
    return nullptr;
}

namespace {
void collect_handlers(Instance* inst, std::vector<Instance*>& out) {
    if (!inst->input_handlers.empty() || !inst->action_handlers.empty()) out.push_back(inst);
    for (auto& c : inst->children) collect_handlers(c.get(), out);
}
}  // namespace

bool Tree::dispatch(const InputEvent& ev) {
    /* An open scope traps input: nothing outside its subtree hears it. */
    Instance* scope = active_scope_owner();
    std::vector<Instance*> chain;
    if (Instance* f = focused_instance()) {
        for (Instance* p = f; p != nullptr && p != root_.get(); p = p->parent) {
            chain.push_back(p);
            if (p == scope) break;
        }
    } else {
        collect_handlers(scope ? scope : root_.get(), chain);
    }
    const KeyEvent* key = std::get_if<KeyEvent>(&ev);
    for (Instance* inst : chain) {
        for (auto& h : inst->input_handlers) {
            if (h(ev)) return true;
        }
        if (!key) continue;
        for (auto& [context, h] : inst->action_handlers) {
            const std::optional<std::string> action = keymap_.lookup(context, *key);
            if (action && h(*action)) return true;
        }
    }
    if (!key) return false;
    const std::optional<std::string> action = keymap_.lookup("global", *key);
    if (action == "focus.next") focus_.next();
    if (action == "focus.prev") focus_.prev();
    return action.has_value();
}

void Tree::rebuild_layout() {
    layout_root_.children.clear();
    statics_.clear();
    collect_hosts(*root_, layout_root_.children, statics_);
}

}  // namespace tui
