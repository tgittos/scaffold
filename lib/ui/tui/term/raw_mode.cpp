#include "raw_mode.hpp"

#include <unistd.h>

namespace tui {

namespace {

/* Bracketed paste makes the terminal wrap pasted text in ESC[200~ ... ESC[201~,
 * so pasted line breaks stay text instead of arriving as Enter. */
constexpr char kPasteOn[] = "\x1b[?2004h";
constexpr char kPasteOff[] = "\x1b[?2004l";

void write_all(int fd, const char* s, size_t n) {
    while (n > 0) {
        const ssize_t w = write(fd, s, n);
        if (w <= 0) return;
        s += w;
        n -= static_cast<size_t>(w);
    }
}

}  // namespace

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
    write_all(fd, kPasteOn, sizeof(kPasteOn) - 1);
    return RawMode(fd, saved);
}

RawMode::RawMode(RawMode&& other) noexcept : fd_(other.fd_), saved_(other.saved_) { other.fd_ = -1; }

RawMode::~RawMode() {
    if (fd_ < 0) return;
    write_all(fd_, kPasteOff, sizeof(kPasteOff) - 1);
    tcsetattr(fd_, TCSANOW, &saved_);
}

}  // namespace tui
