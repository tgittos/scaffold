#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tui {

using FocusId = std::string;

struct FocusOptions {
    FocusId id;
    bool auto_focus = false;
    bool is_active = true;
};

struct FocusState {
    bool focused = false;
    FocusId id;
};

/* Which focusable is focused. Entries belong to a scope; Tab cycles inside
 * the innermost scope only, and popping a scope restores the focus it saved. */
class FocusManager {
public:
    void add(FocusId id, size_t tree_order, bool auto_focus, int scope = 0);
    void remove(const FocusId& id);
    void focus(const FocusId& id);
    void next();
    void prev();
    std::optional<FocusId> current() const { return current_; }

    int push_scope();
    void pop_scope(int scope);
    int active_scope() const { return scopes_.empty() ? 0 : scopes_.back().id; }

    /* Focus the first auto_focus entry of the active scope, else its first
     * entry, when nothing in that scope is focused. */
    void settle();
    void set_on_change(std::function<void(const std::optional<FocusId>& before,
                                          const std::optional<FocusId>& after)> fn) {
        on_change_ = std::move(fn);
    }
    bool contains(const FocusId& id) const;

private:
    struct Entry {
        FocusId id;
        size_t order;
        bool auto_focus;
        int scope;
    };
    struct Scope {
        int id;
        std::optional<FocusId> saved;
    };
    std::vector<const Entry*> in_scope(int scope) const;
    void set_current(std::optional<FocusId> next);
    void step(int dir);

    std::vector<Entry> entries_;
    std::vector<Scope> scopes_;
    std::optional<FocusId> current_;
    int next_scope_ = 1;
    std::function<void(const std::optional<FocusId>&, const std::optional<FocusId>&)> on_change_;
};

}  // namespace tui
