#pragma once

#include <functional>
#include <csignal>
#include <memory>
#include <string>
#include <thread>

namespace tui::app {

/* Replaces fd 1 and fd 2 with pipes while it lives. A reader thread hands
 * each run of complete lines to on_lines; a partial line is handed over once
 * both pipes have been quiet for 100 ms. Destruction restores the fds and
 * hands over what is still buffered; it does not wait for writers that
 * inherited the pipes (child processes) to close them. A fatal signal while
 * it lives restores the fds and replays recent stderr first. */
class FdCapture {
public:
    using OnLines = std::function<void(bool is_err, std::string lines)>;
    static std::unique_ptr<FdCapture> start(OnLines on_lines);
    ~FdCapture();

    /* Duplicates of fd 1 and fd 2 taken before the pipes replaced them. */
    int original_out() const { return saved_[0]; }
    int original_err() const { return saved_[1]; }

private:
    FdCapture() = default;
    void run();

    OnLines on_lines_;
    int saved_[2] = {-1, -1};
    int read_[2] = {-1, -1};
    int stop_[2] = {-1, -1};
    std::thread reader_;
};

/* While fd >= 0 a fatal signal first deletes the terminal's kitty images when
 * *media_images is nonzero, then takes the terminal on fd off the alternate
 * screen, so the crash report lands on the main screen. The pointer is read
 * from the signal handler (an async-signal-safe sig_atomic_t load), so it must
 * outlive the registration. Pass -1 and nullptr to stop. */
void restore_screen_on_crash(int fd, const volatile sig_atomic_t* media_images);

}  // namespace tui::app
