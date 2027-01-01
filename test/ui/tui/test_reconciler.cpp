#include "unity.h"
#include "ui/tui/core/hooks.hpp"

#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace tui;

static int64_t g_now = 0;
static std::vector<std::string> g_log;
static std::map<std::string, std::function<void(int)>> g_setters;
static std::map<std::string, int> g_seen;

extern "C" void setUp(void) {
    g_now = 0;
    g_log.clear();
    g_setters.clear();
    g_seen.clear();
}
extern "C" void tearDown(void) {}

struct Env {
    Scheduler sched{[] { return g_now; }};
    Tree tree{sched, theme_default(), {80, 24}};
    void render(Element e) {
        tree.set_root(std::move(e));
        settle();
    }
    void settle() {
        sched.drain();
        tree.render();
        tree.flush_effects();
    }
};

/* --- counter: render counting and state --- */
struct CounterProps {
    std::string id;
    bool operator==(const CounterProps&) const = default;
};
static Element Counter(const CounterProps& p, Hooks& h) {
    auto [n, set_n] = h.use_state(0);
    g_setters[p.id] = set_n;
    g_seen[p.id] = n;
    g_log.push_back("render " + p.id);
    return Text({}, std::to_string(n));
}

static void test_mount_and_state_update(void) {
    Env env;
    env.render(create(Counter, CounterProps{"a"}));
    TEST_ASSERT_EQUAL_UINT(1, g_log.size());
    g_setters["a"](5);
    env.settle();
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    TEST_ASSERT_EQUAL_INT(5, g_seen["a"]);
    env.render(create(Counter, CounterProps{"a"}));
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
}

static void test_keyed_reorder_keeps_state(void) {
    Env env;
    env.render(Fragment({create(Counter, CounterProps{"A"}, "A"), create(Counter, CounterProps{"B"}, "B")}));
    g_setters["A"](1);
    g_setters["B"](2);
    env.settle();
    env.render(Fragment({create(Counter, CounterProps{"B"}, "B"), create(Counter, CounterProps{"A"}, "A")}));
    TEST_ASSERT_EQUAL_INT(1, g_seen["A"]);
    TEST_ASSERT_EQUAL_INT(2, g_seen["B"]);
}

static void test_unkeyed_reorder_matches_by_position(void) {
    Env env;
    env.render(Fragment({create(Counter, CounterProps{"A"}), create(Counter, CounterProps{"B"})}));
    g_setters["A"](1);
    env.settle();
    env.render(Fragment({create(Counter, CounterProps{"B"}), create(Counter, CounterProps{"A"})}));
    TEST_ASSERT_EQUAL_INT(1, g_seen["B"]);  // B now sits where A's state lives
    TEST_ASSERT_EQUAL_INT(0, g_seen["A"]);
}

/* --- effects --- */
struct EffectProps {
    std::string name;
    int dep = 0;
    bool with_child = false;
    bool operator==(const EffectProps&) const = default;
};
static Element Effecty(const EffectProps& p, Hooks& h) {
    const std::string name = p.name;
    h.use_effect(
        [name] {
            g_log.push_back(name + ".effect");
            return std::function<void()>([name] { g_log.push_back(name + ".cleanup"); });
        },
        Deps::of(p.dep));
    if (p.with_child) return create(Effecty, EffectProps{"C", p.dep});
    return Text({}, name);
}

static void test_effect_order(void) {
    Env env;
    env.render(create(Effecty, EffectProps{"P", 0, true}));
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    TEST_ASSERT_EQUAL_STRING("C.effect", g_log[0].c_str());
    TEST_ASSERT_EQUAL_STRING("P.effect", g_log[1].c_str());
    g_log.clear();
    env.render(create(Effecty, EffectProps{"P", 1, true}));
    std::vector<std::string> expected = {"C.cleanup", "C.effect", "P.cleanup", "P.effect"};
    TEST_ASSERT_EQUAL_UINT(expected.size(), g_log.size());
    for (size_t i = 0; i < expected.size(); i++) TEST_ASSERT_EQUAL_STRING(expected[i].c_str(), g_log[i].c_str());
    g_log.clear();
    env.render(Text({}, "gone"));
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    TEST_ASSERT_EQUAL_STRING("C.cleanup", g_log[0].c_str());
    TEST_ASSERT_EQUAL_STRING("P.cleanup", g_log[1].c_str());
}

/* --- memo and interval --- */
static int g_memo_runs = 0;
struct MemoProps {
    int dep = 0;
    int other = 0;
    bool operator==(const MemoProps&) const = default;
};
static Element Memoed(const MemoProps& p, Hooks& h) {
    h.use_memo<int>([&] { g_memo_runs++; return p.dep * 2; }, Deps::of(p.dep));
    return Text({}, "m");
}

static void test_memo_reruns_only_on_dep_change(void) {
    g_memo_runs = 0;
    Env env;
    env.render(create(Memoed, MemoProps{1, 0}));
    env.render(create(Memoed, MemoProps{1, 5}));
    TEST_ASSERT_EQUAL_INT(1, g_memo_runs);
    env.render(create(Memoed, MemoProps{2, 5}));
    TEST_ASSERT_EQUAL_INT(2, g_memo_runs);
}

static int g_ticks = 0;
struct NoProps {
    bool operator==(const NoProps&) const = default;
};
static Element Ticker(const NoProps&, Hooks& h) {
    h.use_interval(100, [] { g_ticks++; });
    return Text({}, "t");
}

static void test_interval_with_fake_clock(void) {
    g_ticks = 0;
    Env env;
    env.render(create(Ticker, NoProps{}));
    g_now = 250;
    env.sched.run_due();
    TEST_ASSERT_EQUAL_INT(2, g_ticks);
    env.render(Text({}, "x"));
    g_now = 1000;
    env.sched.run_due();
    TEST_ASSERT_EQUAL_INT(2, g_ticks);
}

/* --- context --- */
static Element Consumer(const CounterProps& p, Hooks& h) {
    g_seen[p.id] = h.use_context<int>();
    g_log.push_back("render " + p.id);
    return Text({}, "c");
}
static Element Bystander(const CounterProps& p, Hooks&) {
    g_log.push_back("render " + p.id);
    return Text({}, "b");
}
static Element Wrapper(const CounterProps& p, Hooks&) {
    return Fragment({create(Consumer, CounterProps{p.id}), create(Bystander, CounterProps{"by"})});
}

static void test_context_change_rerenders_consumers_only(void) {
    Env env;
    const Element body = create(Wrapper, CounterProps{"con"});
    env.render(Provider<int>(1, {body}));
    TEST_ASSERT_EQUAL_INT(1, g_seen["con"]);
    g_log.clear();
    env.render(Provider<int>(2, {body}));
    TEST_ASSERT_EQUAL_INT(2, g_seen["con"]);
    TEST_ASSERT_EQUAL_UINT(1, g_log.size());
    TEST_ASSERT_EQUAL_STRING("render con", g_log[0].c_str());
}

/* --- store --- */
struct AppState {
    int a = 0;
    int b = 0;
};
static Store<AppState>* g_store = nullptr;
static int select_a(const AppState& s) { return s.a; }
static Element StoreReader(const NoProps&, Hooks& h) {
    g_seen["a"] = h.use_store(*g_store, select_a);
    g_log.push_back("render");
    return Text({}, "s");
}

static void test_store_selection(void) {
    Env env;
    Store<AppState> store(env.sched, {});
    g_store = &store;
    env.render(create(StoreReader, NoProps{}));
    store.dispatch([](AppState& s) { s.b = 9; });
    env.settle();
    TEST_ASSERT_EQUAL_UINT(1, g_log.size());
    store.dispatch([](AppState& s) { s.a = 3; });
    env.settle();
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    TEST_ASSERT_EQUAL_INT(3, g_seen["a"]);
    env.render(Text({}, "x"));
    g_store = nullptr;
}

/* --- cross-thread setters --- */
static std::function<void(std::function<int(const int&)>)> g_inc;
static Element Accumulator(const NoProps&, Hooks& h) {
    auto [n, set] = h.use_state_fn(0);
    g_inc = set;
    g_seen["acc"] = n;
    return Text({}, "a");
}

static void test_setters_from_threads(void) {
    Env env;
    env.render(create(Accumulator, NoProps{}));
    /* Each render reassigns g_inc on this thread, so workers call a copy. */
    const auto inc = g_inc;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; t++) {
        threads.emplace_back([inc] {
            for (int i = 0; i < 1000; i++) inc([](const int& v) { return v + 1; });
        });
    }
    for (int i = 0; i < 50; i++) env.settle();
    for (auto& th : threads) th.join();
    env.settle();
    TEST_ASSERT_EQUAL_INT(4000, g_seen["acc"]);
}

/* --- callbacks are always the newest --- */
struct CallbackProps {
    Callback<void()> on_fire;
    bool operator==(const CallbackProps&) const = default;
};
static Callback<void()> g_fire;
static Element Child(const CallbackProps& p, Hooks&) {
    g_log.push_back("child render");
    g_fire = p.on_fire;
    return Text({}, "c");
}

static void test_new_callback_rerenders_and_timer_sees_it(void) {
    Env env;
    int which = 0;
    env.render(create(Child, CallbackProps{[&] { which = 1; }}));
    env.render(create(Child, CallbackProps{[&] { which = 2; }}));
    TEST_ASSERT_EQUAL_UINT(2, g_log.size());
    g_fire();
    TEST_ASSERT_EQUAL_INT(2, which);
}

struct TimerProps {
    int n = 0;
    Callback<void()> cb;
    bool operator==(const TimerProps&) const = default;
};
static Element TimerChild(const TimerProps& p, Hooks& h) {
    h.use_interval(100, [&p] { p.cb(); });
    return Text({}, "t");
}

static void test_interval_closure_reads_live_props(void) {
    Env env;
    int which = 0;
    env.render(create(TimerChild, TimerProps{1, [&] { which = 1; }}));
    env.render(create(TimerChild, TimerProps{1, [&] { which = 2; }}));
    g_now = 150;
    env.sched.run_due();
    TEST_ASSERT_EQUAL_INT(2, which);
}

static void test_equal_props_keep_element_alive(void) {
    Env env;
    env.render(create(Counter, CounterProps{"k"}));
    Instance& root = env.tree.root_instance();
    const Element first = root.children[0]->element;
    env.render(create(Counter, CounterProps{"k"}));
    TEST_ASSERT_TRUE(root.children[0]->element == first);
}

static void test_store_destroyed_before_tree(void) {
    Env env;
    {
        Store<AppState> store(env.sched, {});
        g_store = &store;
        env.render(create(StoreReader, NoProps{}));
        store.dispatch([](AppState& s) { s.a = 1; });
    }
    g_store = nullptr;
    env.sched.drain();
    env.render(Text({}, "after"));
    TEST_PASS();
}

static void test_null_child_holds_its_position(void) {
    Env env;
    env.render(Fragment({nullptr, create(Counter, CounterProps{"N"})}));
    g_setters["N"](7);
    env.settle();
    env.render(Fragment({Text({}, "banner"), create(Counter, CounterProps{"N"})}));
    TEST_ASSERT_EQUAL_INT(7, g_seen["N"]);
}

static void test_unmount_counts(void) {
    Env env;
    env.render(Fragment({create(Counter, CounterProps{"A"}), Box({}, {Text({}, "x")})}));
    TEST_ASSERT_EQUAL_UINT(5, env.tree.mounted_count());
    env.render(Fragment({}));
    TEST_ASSERT_EQUAL_UINT(1, env.tree.mounted_count());
}

/* A component queued for render and then unmounted before the render runs is
 * skipped, not touched. */
static void test_queued_component_unmounted_before_render(void) {
    Env env;
    env.render(create(Counter, CounterProps{"Q"}));
    g_setters["Q"](3);
    env.sched.drain();  // the setter queues Q
    env.tree.set_root(Text({}, "gone"));
    env.tree.render();
    TEST_ASSERT_EQUAL_UINT(1, env.tree.mounted_count());
}

/* A focusable that appears or goes inactive on a later render is picked up
 * without any other component re-rendering with a focus hook. */
struct FocusProps {
    bool active = false;
    bool operator==(const FocusProps&) const = default;
};
static Element Focusy(const FocusProps& p, Hooks& h) {
    h.use_focus({.id = "focusy", .auto_focus = true, .is_active = p.active});
    return Text({}, "f");
}
static Element FocusHolder(const FocusProps& p, Hooks&) { return create(Focusy, p); }

static void test_focusable_mounting_later_gets_focus(void) {
    Env env;
    env.render(Text({}, "no focusable"));
    TEST_ASSERT_FALSE(env.tree.focus().current().has_value());
    env.render(create(FocusHolder, FocusProps{true}));
    TEST_ASSERT_EQUAL_STRING("focusy", env.tree.focus().current().value_or("").c_str());
    env.render(create(FocusHolder, FocusProps{false}));
    TEST_ASSERT_FALSE(env.tree.focus().current().has_value());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_mount_and_state_update);
    RUN_TEST(test_keyed_reorder_keeps_state);
    RUN_TEST(test_unkeyed_reorder_matches_by_position);
    RUN_TEST(test_effect_order);
    RUN_TEST(test_memo_reruns_only_on_dep_change);
    RUN_TEST(test_interval_with_fake_clock);
    RUN_TEST(test_context_change_rerenders_consumers_only);
    RUN_TEST(test_store_selection);
    RUN_TEST(test_setters_from_threads);
    RUN_TEST(test_new_callback_rerenders_and_timer_sees_it);
    RUN_TEST(test_interval_closure_reads_live_props);
    RUN_TEST(test_equal_props_keep_element_alive);
    RUN_TEST(test_store_destroyed_before_tree);
    RUN_TEST(test_null_child_holds_its_position);
    RUN_TEST(test_unmount_counts);
    RUN_TEST(test_queued_component_unmounted_before_render);
    RUN_TEST(test_focusable_mounting_later_gets_focus);
    return UNITY_END();
}
