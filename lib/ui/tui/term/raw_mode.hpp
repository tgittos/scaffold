#pragma once

#include <optional>
#include <termios.h>

namespace tui {

/* Puts a terminal into raw input mode with bracketed paste for its lifetime:
 * no line buffering, echo or flow control; ISIG stays on so Ctrl-C still
 * raises SIGINT. */
class RawMode {
public:
    static std::optional<RawMode> enter(int fd);
    RawMode(RawMode&& other) noexcept;
    RawMode& operator=(RawMode&&) = delete;
    ~RawMode();

private:
    RawMode(int fd, const termios& saved) : fd_(fd), saved_(saved) {}
    int fd_;
    termios saved_;
};

}  // namespace tui
