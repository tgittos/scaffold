#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace tui {

using Clock = std::function<int64_t()>;  // monotonic milliseconds

/* The UI thread's work queue. post() is safe from any thread and calls the
 * wake function so the owner can pump; timers and draining run on the UI
 * thread only. */
class Scheduler {
public:
    explicit Scheduler(Clock clock) : clock_(std::move(clock)) {}

    void post(std::function<void()> fn);
    void set_wake(std::function<void()> fn);

    int add_timer(int interval_ms, std::function<void()> fn);
    void remove_timer(int id);
    std::optional<int64_t> next_deadline() const;
    void run_due();

    bool drain();  // true if anything ran
    int64_t now() const { return clock_(); }

private:
    struct Timer {
        int interval;
        int64_t due;
        std::function<void()> fn;
    };
    Clock clock_;
    std::mutex mu_;
    std::vector<std::function<void()>> queue_;
    std::function<void()> wake_;
    std::map<int, Timer> timers_;
    int next_id_ = 1;
};

}  // namespace tui
