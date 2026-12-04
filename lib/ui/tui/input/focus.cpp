#include "focus.hpp"

#include <algorithm>

namespace tui {

std::vector<const FocusManager::Entry*> FocusManager::in_scope(int scope) const {
    std::vector<const Entry*> out;
    for (const Entry& e : entries_) {
        if (e.scope == scope) out.push_back(&e);
    }
    std::sort(out.begin(), out.end(), [](const Entry* a, const Entry* b) { return a->order < b->order; });
    return out;
}

bool FocusManager::contains(const FocusId& id) const {
    return std::any_of(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.id == id; });
}

void FocusManager::set_current(std::optional<FocusId> next) {
    if (next == current_) return;
    const std::optional<FocusId> before = current_;
    current_ = std::move(next);
    if (on_change_) on_change_(before, current_);
}

void FocusManager::add(FocusId id, size_t tree_order, bool auto_focus, int scope) {
    for (Entry& e : entries_) {
        if (e.id == id) {
            e.order = tree_order;
            e.auto_focus = auto_focus;
            e.scope = scope;
            return;
        }
    }
    entries_.push_back({std::move(id), tree_order, auto_focus, scope});
}

void FocusManager::remove(const FocusId& id) {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.id == id; });
    if (it == entries_.end()) return;
    const Entry gone = *it;
    entries_.erase(it);
    if (current_ != id) return;
    const std::vector<const Entry*> rest = in_scope(gone.scope);
    for (const Entry* e : rest) {
        if (e->order > gone.order) {
            set_current(e->id);
            return;
        }
    }
    set_current(rest.empty() ? std::nullopt : std::optional<FocusId>(rest.front()->id));
}

void FocusManager::focus(const FocusId& id) {
    if (contains(id)) set_current(id);
}

void FocusManager::step(int dir) {
    const std::vector<const Entry*> list = in_scope(active_scope());
    if (list.empty()) return;
    int at = -1;
    for (size_t i = 0; i < list.size(); i++) {
        if (current_ && list[i]->id == *current_) at = static_cast<int>(i);
    }
    const int n = static_cast<int>(list.size());
    const int next = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + dir) % n + n) % n;
    set_current(list[static_cast<size_t>(next)]->id);
}

void FocusManager::next() { step(1); }
void FocusManager::prev() { step(-1); }

int FocusManager::push_scope() {
    const int id = next_scope_++;
    scopes_.push_back({id, current_});
    return id;
}

void FocusManager::pop_scope(int scope) {
    const auto it = std::find_if(scopes_.begin(), scopes_.end(), [&](const Scope& s) { return s.id == scope; });
    if (it == scopes_.end()) return;
    const std::optional<FocusId> saved = it->saved;
    const bool top = std::next(it) == scopes_.end();
    scopes_.erase(it);
    if (top) set_current(saved && contains(*saved) ? saved : std::nullopt);
}

void FocusManager::settle() {
    const std::vector<const Entry*> list = in_scope(active_scope());
    for (const Entry* e : list) {
        if (current_ && e->id == *current_) return;
    }
    if (list.empty()) {
        /* An empty modal scope still traps: nothing outside it stays focused. */
        set_current(std::nullopt);
        return;
    }
    for (const Entry* e : list) {
        if (e->auto_focus) {
            set_current(e->id);
            return;
        }
    }
    set_current(list.front()->id);
}

}  // namespace tui
