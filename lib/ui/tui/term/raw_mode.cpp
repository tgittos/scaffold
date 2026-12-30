#include "raw_mode.hpp"

#include <unistd.h>

namespace tui {

namespace {

void write_all(int fd, const char* s, size_t n) {
    while (n > 0) {
        const ssize_t w = write(fd, s, n);
        if (w <= 0) return;
        s += w;
        n -= static_cast<size_t>(w);
    }
}

termios make_raw(const termios& saved) {
    termios raw = saved;
    raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | IEXTEN);
    raw.c_iflag &= ~static_cast<tcflag_t>(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
#ifdef VDSUSP
    /* BSD and macOS: ISIG would make Ctrl-Y (emacs yank) send SIGTSTP. */
    raw.c_cc[VDSUSP] = _POSIX_VDISABLE;
#endif
    return raw;
}

}  // namespace

std::optional<RawMode> RawMode::enter(int fd) {
    termios saved{};
    if (tcgetattr(fd, &saved) != 0) return std::nullopt;
    const termios raw = make_raw(saved);
    if (tcsetattr(fd, TCSANOW, &raw) != 0) return std::nullopt;
    write_all(fd, kInputModesOn, sizeof(kInputModesOn) - 1);
    return RawMode(fd, saved);
}

RawMode::RawMode(RawMode&& other) noexcept : fd_(other.fd_), saved_(other.saved_) { other.fd_ = -1; }

void RawMode::resume() {
    if (fd_ < 0) return;
    const termios raw = make_raw(saved_);
    tcsetattr(fd_, TCSANOW, &raw);
}

RawMode::~RawMode() {
    if (fd_ < 0) return;
    write_all(fd_, kInputModesOff, sizeof(kInputModesOff) - 1);
    tcsetattr(fd_, TCSANOW, &saved_);
}

}  // namespace tui
