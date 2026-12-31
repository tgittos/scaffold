#include "backend.hpp"

#include <cerrno>
#include <cstdlib>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace tui {

namespace {

int env_int(const char* name) {
    const char* v = std::getenv(name);
    if (v == nullptr) return 0;
    const int n = std::atoi(v);
    return n > 0 ? n : 0;
}

}  // namespace

std::unique_ptr<TtyBackend> TtyBackend::open(int fd, TermStyleCaps caps) {
    const int copy = ::dup(fd);
    if (copy < 0) return nullptr;
    return std::unique_ptr<TtyBackend>(new TtyBackend(copy, caps));
}

TtyBackend::~TtyBackend() { ::close(fd_); }

void TtyBackend::write(std::string_view bytes) {
    while (!bytes.empty()) {
        const ssize_t n = ::write(fd_, bytes.data(), bytes.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                /* A non-blocking terminal (shared with a child) is full: wait
                 * rather than drop the rest of the frame. */
                struct pollfd p{fd_, POLLOUT, 0};
                if (::poll(&p, 1, -1) >= 0 || errno == EINTR) continue;
            }
            return;
        }
        bytes.remove_prefix(static_cast<size_t>(n));
    }
}

Size TtyBackend::size() const {
    const CellMetrics m = metrics();
    return {m.cols, m.rows};
}

CellMetrics TtyBackend::metrics() const {
    struct winsize ws{};
    if (::ioctl(fd_, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        return {ws.ws_col, ws.ws_row, ws.ws_xpixel, ws.ws_ypixel};
    }
    const int cols = env_int("COLUMNS"), rows = env_int("LINES");
    return {cols > 0 ? cols : 80, rows > 0 ? rows : 24, 0, 0};
}

}  // namespace tui
