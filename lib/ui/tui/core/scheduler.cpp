#include "scheduler.hpp"

namespace tui {

void Scheduler::post(std::function<void()> fn) {
    std::function<void()> wake;
    {
        std::lock_guard lock(mu_);
        queue_.push_back(std::move(fn));
        wake = wake_;
    }
    if (wake) wake();
}

void Scheduler::set_wake(std::function<void()> fn) {
    std::lock_guard lock(mu_);
    wake_ = std::move(fn);
}

int Scheduler::add_timer(int interval_ms, std::function<void()> fn) {
    const int id = next_id_++;
    timers_[id] = Timer{interval_ms, clock_() + interval_ms, std::move(fn)};
    return id;
}

void Scheduler::remove_timer(int id) { timers_.erase(id); }

std::optional<int64_t> Scheduler::next_deadline() const {
    std::optional<int64_t> best;
    for (const auto& [id, t] : timers_) {
        if (!best || t.due < *best) best = t.due;
    }
    return best;
}

void Scheduler::run_due() {
    const int64_t now = clock_();
    std::vector<int> due;
    for (const auto& [id, t] : timers_) {
        if (t.due <= now) due.push_back(id);
    }
    for (int id : due) {
        auto it = timers_.find(id);
        if (it == timers_.end()) continue;  // removed by an earlier callback
        /* Fire once per elapsed interval so animation keeps its cadence
         * under a fake clock; a timer far behind catches up by rescheduling. */
        while (it != timers_.end() && it->second.due <= now) {
            it->second.due += it->second.interval > 0 ? it->second.interval : 1;
            std::function<void()> fn = it->second.fn;
            fn();
            it = timers_.find(id);
        }
    }
}

bool Scheduler::drain() {
    std::vector<std::function<void()>> work;
    {
        std::lock_guard lock(mu_);
        work.swap(queue_);
    }
    for (auto& fn : work) fn();
    return !work.empty();
}

}  // namespace tui
