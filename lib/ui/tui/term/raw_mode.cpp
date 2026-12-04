#include "raw_mode.hpp"

#include <unistd.h>

namespace tui {

std::optional<RawMode> RawMode::enter(int fd) {
    termios saved{};
    if (tcgetattr(fd, &saved) != 0) return std::nullopt;
    termios raw = saved;
    raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | IEXTEN);
    raw.c_iflag &= ~static_cast<tcflag_t>(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
#ifdef VDSUSP
    /* BSD and macOS: ISIG would make Ctrl-Y (emacs yank) send SIGTSTP. */
    raw.c_cc[VDSUSP] = _POSIX_VDISABLE;
#endif
    if (tcsetattr(fd, TCSANOW, &raw) != 0) return std::nullopt;
    return RawMode(fd, saved);
}

RawMode::RawMode(RawMode&& other) noexcept : fd_(other.fd_), saved_(other.saved_) { other.fd_ = -1; }

RawMode::~RawMode() {
    if (fd_ >= 0) tcsetattr(fd_, TCSANOW, &saved_);
}

}  // namespace tui
