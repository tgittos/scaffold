#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "../geometry.hpp"
#include "../layout/layout.hpp"
#include "../input/events.hpp"
#include "../input/focus.hpp"
#include "../input/keymap.hpp"
#include "../style/theme.hpp"
#include "element.hpp"
#include "scheduler.hpp"

namespace tui {

class Tree;

/* Dependency list for use_effect / use_memo. Deps::of() with no values never
 * changes (run once); Deps::always() never compares equal (run every render). */
class Deps {
public:
    template <class... Ts>
    static Deps of(const Ts&... values) {
        using Tuple = std::tuple<Ts...>;
        Deps d;
        d.tag_ = &type_tag<Tuple>;
        d.value_ = std::make_shared<const Tuple>(values...);
        d.equal_ = [](const void* a, const void* b) {
            return *static_cast<const Tuple*>(a) == *static_cast<const Tuple*>(b);
        };
        return d;
    }
    static Deps always() { return Deps{}; }

    bool operator==(const Deps& o) const {
        if (!value_ || !o.value_ || tag_ != o.tag_) return false;
        return equal_(value_.get(), o.value_.get());
    }

private:
    template <class T>
    static inline const char type_tag = 0;
    const void* tag_ = nullptr;
    std::shared_ptr<const void> value_;
    bool (*equal_)(const void*, const void*) = nullptr;
};

/* Shared state outside the tree. dispatch() is safe from any thread; the
 * mutation runs on the UI thread, then subscribers are told. A store may be
 * destroyed before the trees reading it or with dispatches still queued:
 * both check its liveness token. */
template <class S>
class Store {
public:
    Store(Scheduler& sched, S initial) : sched_(sched), state_(std::move(initial)) {}
    ~Store() { *alive_ = false; }
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    std::shared_ptr<bool> token() const { return alive_; }

    const S& state() const { return state_; }
    void dispatch(std::function<void(S&)> mutate) {
        /* Shared, so the posted closure stays small: GCC misreports a large
         * std::function capture as out of bounds (-Warray-bounds). */
        auto m = std::make_shared<std::function<void(S&)>>(std::move(mutate));
        sched_.post([this, alive = alive_, m] {
            if (!*alive) return;
            (*m)(state_);
            const auto subs = subs_;
            for (const auto& [id, fn] : subs) {
                if (subs_.contains(id)) fn();
            }
        });
    }
    int subscribe(std::function<void()> fn) {
        const int id = next_++;
        subs_[id] = std::move(fn);
        return id;
    }
    void unsubscribe(int id) { subs_.erase(id); }

private:
    Scheduler& sched_;
    S state_;
    std::map<int, std::function<void()>> subs_;
    int next_ = 1;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

struct HookSlot {
    const void* tag = nullptr;
    virtual ~HookSlot() = default;
    virtual void unmount() {}
    virtual void flush() {}  // run pending effects after commit
};

template <class T>
struct ValueSlot : HookSlot {
    T value;
    explicit ValueSlot(T v) : value(std::move(v)) {}
};

struct EffectSlot : HookSlot {
    std::function<std::function<void()>()> fn;
    std::function<void()> cleanup;
    Deps deps;
    bool ran = false;
    bool pending = false;
    void unmount() override {
        if (cleanup) cleanup();
        cleanup = nullptr;
    }
    void flush() override {
        if (!pending) return;
        pending = false;
        if (cleanup) cleanup();
        cleanup = fn ? fn() : nullptr;
    }
};

struct UnsubscribeSlot : HookSlot {
    std::function<void()> unsubscribe;
    void unmount() override {
        if (unsubscribe) unsubscribe();
        unsubscribe = nullptr;
    }
};

/* One mounted element. Components own hook slots and render to a single
 * child; Box and Text own a layout node. */
struct Instance {
    NodeKind kind = NodeKind::Fragment;
    Key key;
    AnyFn fn = nullptr;
    Element element;
    Instance* parent = nullptr;
    std::vector<std::unique_ptr<Instance>> children;
    std::vector<std::unique_ptr<HookSlot>> hooks;
    bool dirty = false;
    bool queued = false;          // in the tree's dirty list
    bool watched_listed = false;  // in the tree's watched list
    bool cursor_listed = false;   // in the tree's cursor list
    bool hooked_listed = false;   // in the tree's hook list
    bool rendered = false;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    LayoutNode layout;
    size_t slot = 0;  // index among the parent's child elements
    size_t static_committed = 0;
    std::optional<Point> cursor;
    std::optional<Rect> watched_rect;  // what use_layout_rect() returned on the last render
    /* Text measurement memo: a leaf is measured at a couple of widths per
     * layout pass (natural and flexed) and again in content_height(), so a
     * few entries pay off. Cleared when the element changes. */
    struct MeasureEntry {
        const Node* element = nullptr;
        int width = 0;
        Size size;
    };
    MeasureEntry measures[4];
    int measure_next = 0;

    /* Input: handlers registered by this render; focusable and scope state. */
    std::vector<std::function<bool(const InputEvent&)>> input_handlers;
    std::vector<std::pair<std::string, std::function<bool(std::string_view)>>> action_handlers;
    std::optional<FocusOptions> focusable;
    bool focus_scope = false;

    /* Context: a provider exposes a value with a version; consumers record
     * which providers they read so either side can detach on unmount. */
    const void* provider_tag = nullptr;
    const void* provider_value = nullptr;
    std::vector<Instance*> consumers;
    std::vector<Instance*> providers_read;
};

template <class T>
inline const char context_tag = 0;

/* Hook calls must happen in the same order on every render. Setters may be
 * called from any thread, but not after the Scheduler (and so the Root) is
 * destroyed: stop worker threads first. Closures that outlive a render, such
 * as effects whose deps do not change, must capture values, not references
 * to props. */
class Hooks {
public:
    Hooks(Instance& inst, Tree& tree) : inst_(inst), tree_(tree) {}
    void finish();  // checks hook order

    template <class T>
    std::pair<const T&, std::function<void(T)>> use_state(T initial) {
        auto& s = slot<ValueSlot<T>>([&] { return std::make_unique<ValueSlot<T>>(std::move(initial)); });
        return {s.value, setter<T>(&s, [](T& cur, T next) { cur = std::move(next); })};
    }

    template <class T>
    std::pair<const T&, std::function<void(std::function<T(const T&)>)>> use_state_fn(T initial) {
        auto& s = slot<ValueSlot<T>>([&] { return std::make_unique<ValueSlot<T>>(std::move(initial)); });
        return {s.value, setter<std::function<T(const T&)>>(
                             &s, [](T& cur, std::function<T(const T&)> f) { cur = f(cur); })};
    }

    template <class S, class A>
    std::pair<const S&, std::function<void(A)>> use_reducer(S (*reduce)(S, const A&), S initial) {
        auto& s = slot<ValueSlot<S>>([&] { return std::make_unique<ValueSlot<S>>(std::move(initial)); });
        return {s.value, setter<A>(&s, [reduce](S& cur, A a) { cur = reduce(std::move(cur), a); })};
    }

    template <class T>
    T& use_ref(T initial) {
        return slot<ValueSlot<T>>([&] { return std::make_unique<ValueSlot<T>>(std::move(initial)); }).value;
    }

    template <class T>
    const T& use_memo(std::function<T()> fn, Deps deps) {
        struct MemoSlot : HookSlot {
            std::optional<T> value;
            Deps deps;
        };
        auto& s = slot<MemoSlot>([] { return std::make_unique<MemoSlot>(); });
        if (!s.value || !(s.deps == deps)) {
            s.value = fn();
            s.deps = std::move(deps);
        }
        return *s.value;
    }

    void use_effect(std::function<std::function<void()>()> fn, Deps deps);
    void use_interval(int ms, std::function<void()> fn);

    template <class T>
    const T& use_context() {
        for (Instance* p = inst_.parent; p != nullptr; p = p->parent) {
            if (p->provider_tag == &context_tag<T>) {
                attach_consumer(p);
                return *static_cast<const T*>(p->provider_value);
            }
        }
        static const T fallback{};
        return fallback;
    }

    /* Used by Provider<T>: publishes value; consumers re-render when it changes. */
    template <class T>
    void provide(const T& value) {
        auto& s = slot<ValueSlot<T>>([&] { return std::make_unique<ValueSlot<T>>(value); });
        if (!(s.value == value)) {
            s.value = value;
            notify_consumers();
        }
        inst_.provider_tag = &context_tag<T>;
        inst_.provider_value = &s.value;
    }

    template <class S, class R>
    R use_store(Store<S>& store, R (*select)(const S&)) {
        struct StoreSlot : UnsubscribeSlot {
            R last{};
        };
        auto& s = slot<StoreSlot>([&] {
            auto made = std::make_unique<StoreSlot>();
            StoreSlot* raw = made.get();
            std::shared_ptr<bool> alive = inst_.alive;
            Instance* inst = &inst_;
            Tree* tree = &tree_;
            const int id = store.subscribe([raw, alive, inst, tree, &store, select] {
                if (*alive && !(select(store.state()) == raw->last)) mark_dirty(*tree, inst);
            });
            made->unsubscribe = [&store, id, alive = store.token()] {
                if (*alive) store.unsubscribe(id);
            };
            return made;
        });
        s.last = select(store.state());
        return s.last;
    }

    const Theme& use_theme();
    Size use_terminal_size();
    int64_t now() const;  // the scheduler clock, in ms
    Rect use_layout_rect();
    /* Returns a reader of content_height() for this instance's first host on
     * the last laid-out frame, evaluated when called; valid while mounted. */
    std::function<int()> use_content_height();
    void use_cursor(std::optional<Point> local);

    /* Input reaches the focused component first, then its ancestors, then
     * the global keymap; a handler returning true stops it. With nothing
     * focused, every component with handlers is tried in tree order. */
    void use_input(std::function<bool(const InputEvent&)> handler, bool active = true);
    FocusState use_focus(FocusOptions options);
    FocusManager& use_focus_manager();
    void use_action(std::string context, std::function<bool(std::string_view action)> handler);
    void use_focus_scope(bool active);  // Tab stays inside this subtree while active

private:
    template <class SlotT, class Make>
    SlotT& slot(Make make) {
        static const char tag = 0;
        if (index_ < inst_.hooks.size()) {
            HookSlot* s = inst_.hooks[index_].get();
            if (s->tag != &tag) order_violation();
            index_++;
            return *static_cast<SlotT*>(s);
        }
        if (inst_.rendered) order_violation();
        auto made = make();
        made->tag = &tag;
        SlotT& ref = *made;
        inst_.hooks.push_back(std::move(made));
        index_++;
        return ref;
    }

    template <class V, class Arg, class F>
    std::function<void(Arg)> make_setter(ValueSlot<V>* s, F apply) {
        /* One shared context keeps the lambdas small: GCC 14 reports a false
         * -Warray-bounds on libc++ std::function for large captures. */
        struct Ctx {
            std::shared_ptr<bool> alive;
            Instance* inst;
            Tree* tree;
            Scheduler* sched;
            ValueSlot<V>* slot;
            F apply;
        };
        auto ctx = std::make_shared<Ctx>(Ctx{inst_.alive, &inst_, &tree_, &scheduler(tree_), s, std::move(apply)});
        return [ctx](Arg a) {
            auto arg = std::make_shared<Arg>(std::move(a));
            ctx->sched->post([ctx, arg] {
                if (!*ctx->alive) return;
                ctx->apply(ctx->slot->value, std::move(*arg));
                mark_dirty(*ctx->tree, ctx->inst);
            });
        };
    }

    template <class Arg, class V, class F>
    std::function<void(Arg)> setter(ValueSlot<V>* s, F apply) {
        return make_setter<V, Arg>(s, apply);
    }

    void attach_consumer(Instance* provider);
    void notify_consumers();
    [[noreturn]] void order_violation();
    static void mark_dirty(Tree& t, Instance* inst);
    static Scheduler& scheduler(Tree& t);

    Instance& inst_;
    Tree& tree_;
    size_t index_ = 0;
};

template <class T>
    requires std::equality_comparable<T>
struct ProviderProps {
    T value;
    std::vector<Element> children;
    bool operator==(const ProviderProps&) const = default;
};

template <class T>
Element provider_render(const ProviderProps<T>& p, Hooks& h) {
    h.provide(p.value);
    return Fragment(p.children);
}

template <class T>
Element Provider(T value, std::vector<Element> children) {
    return create(provider_render<T>, ProviderProps<T>{std::move(value), std::move(children)});
}

/* Owns the instance tree for one root element. */
class Tree {
public:
    Tree(Scheduler& sched, const Theme& theme, Size terminal);
    ~Tree();
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;

    void set_root(Element e);
    bool render();          // reconcile and re-render dirty components; true if anything changed
    void flush_effects();   // pending effects, children before parents
    /* Lays out at the given size, re-rendering components whose
     * use_layout_rect() value the layout changed until it settles. */
    void layout(int width, std::optional<int> height);
    LayoutNode& layout_root() { return layout_root_; }
    Instance& root_instance() { return *root_; }
    void set_terminal_size(Size s);
    void set_theme(const Theme& t);
    size_t mounted_count() const;

    Scheduler& scheduler() { return sched_; }
    const Theme& theme() const { return theme_; }
    Size terminal_size() const { return size_; }

    FocusManager& focus() { return focus_; }
    Keymap& keymap() { return keymap_; }
    /* Focused component, its ancestors, then "global". True when a handler or
     * a global binding consumed the event. */
    bool dispatch(const InputEvent& ev);
    bool has_statics() const { return !statics_.empty(); }
    std::optional<Point> cursor_point();  // where the focused input draws its cursor
    const std::vector<Instance*>& statics() const { return statics_; }

private:
    friend class Hooks;
    /* An instance tracked in a list that outlives it: the alive token says
     * whether the instance is still mounted. */
    struct Tracked {
        Instance* inst = nullptr;
        std::shared_ptr<bool> alive;
    };
    void mark_dirty(Instance* inst);
    void invalidate(Instance* inst);
    void reconcile_children(Instance* parent, const std::vector<Element>& elements);
    std::unique_ptr<Instance> mount(const Element& e, Instance* parent);
    void update(Instance* inst, const Element& e);
    void render_component(Instance* inst);
    void unmount(Instance* inst);
    bool render_dirty();
    bool mark_moved();
    void rebuild_layout();
    void mark_all_dirty(Instance* inst);
    void sync_focus();
    void collect_focus(Instance* inst, Instance* scope_owner, std::vector<std::pair<Instance*, Instance*>>& focusables,
                       std::vector<Instance*>& scopes);
    Instance* focused_instance();
    Instance* live_owner(const FocusId& id);
    Instance* active_scope_owner();

    Scheduler& sched_;
    Theme theme_;
    Size size_;
    std::unique_ptr<Instance> root_;
    Element pending_root_;
    bool root_changed_ = false;
    bool changed_ = false;
    bool focus_dirty_ = true;
    bool structure_changed_ = true;
    std::vector<Tracked> dirty_;    // components to render
    std::vector<Tracked> watched_;  // components watching use_layout_rect()
    std::vector<Tracked> cursors_;  // components with a cursor
    std::vector<Tracked> hooked_;   // components with hook slots, children first
    std::vector<Instance*> statics_;  // mounted Static nodes
    LayoutNode layout_root_;
    FocusManager focus_;
    Keymap keymap_;
    struct ScopeEntry {
        int id;
        std::shared_ptr<bool> alive;
    };
    std::map<Instance*, ScopeEntry> scopes_;
    struct FocusOwner {
        Instance* inst = nullptr;
        std::shared_ptr<bool> alive;
    };
    std::map<FocusId, FocusOwner> focus_owners_;
};

}  // namespace tui
