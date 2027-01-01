#include "capture.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <poll.h>
#include <atomic>
#include <csignal>
#include <ctime>
#include <iterator>
#include <unistd.h>

#include "../render/fullscreen_renderer.hpp"

namespace tui::app {

namespace {

constexpr int kQuietMs = 100;

/* A crash while capture runs: put the real fds back and copy what is still in
 * the pipes there, so the crash report reaches the terminal, then let the
 * previous disposition handle the signal. Async-signal-safe calls only. */
const int kFatalSignals[] = {SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL};
volatile sig_atomic_t g_saved[2] = {-1, -1};
volatile sig_atomic_t g_read[2] = {-1, -1};
struct sigaction g_previous[5];
/* The last bytes the reader took from the stderr pipe; they may still be a
 * partial line or an unpainted transcript item when a crash hits. */
char g_err_tail[4096];
volatile sig_atomic_t g_err_tail_end = 0;  // bytes appended so far; indexed modulo the buffer size
/* Set before the reader reads the stderr pipe and cleared once the bytes are
 * in the tail, so the handler can tell whether bytes it missed in the pipe
 * are on their way into the tail. */
std::atomic<bool> g_err_reading{false};
/* What the handler drains from the stderr pipe, written after the tail it
 * follows. */
char g_err_drained[65536];
volatile sig_atomic_t g_screen_fd = -1;
const volatile sig_atomic_t* g_media_images = nullptr;

void remember_err(const char* bytes, size_t n) {
    size_t end = static_cast<size_t>(g_err_tail_end);
    for (size_t i = 0; i < n; i++) g_err_tail[end++ % sizeof(g_err_tail)] = bytes[i];
    g_err_tail_end = static_cast<sig_atomic_t>(end);
}

void replay_err_tail() {
    const size_t end = static_cast<size_t>(g_err_tail_end);
    const size_t len = end < sizeof(g_err_tail) ? end : sizeof(g_err_tail);
    const size_t start = (end - len) % sizeof(g_err_tail);
    const size_t first = len < sizeof(g_err_tail) - start ? len : sizeof(g_err_tail) - start;
    (void)!::write(2, g_err_tail + start, first);
    (void)!::write(2, g_err_tail, len - first);
}

void on_fatal(int sig) {
    if (g_screen_fd >= 0) {
        if (g_media_images && *g_media_images)
            (void)!::write(g_screen_fd, kDeleteAllImages, sizeof(kDeleteAllImages) - 1);
        (void)!::write(g_screen_fd, kFullscreenOff, sizeof(kFullscreenOff) - 1);
        (void)!::write(g_screen_fd, kInputModesOff, sizeof(kInputModesOff) - 1);
    }
    for (int i = 0; i < 2; i++) {
        if (g_saved[i] >= 0) ::dup2(g_saved[i], i + 1);
    }
    char buf[4096];
    ssize_t n;
    if (g_saved[0] >= 0) {
        while ((n = ::read(g_read[0], buf, sizeof(buf))) > 0) (void)!::write(1, buf, static_cast<size_t>(n));
    }
    if (g_saved[1] >= 0) {
        size_t drained = 0;
        while (drained < sizeof(g_err_drained) &&
               (n = ::read(g_read[1], g_err_drained + drained, sizeof(g_err_drained) - drained)) > 0) {
            drained += static_cast<size_t>(n);
        }
        for (int i = 0; i < 50 && g_err_reading.load(); i++) {
            const struct timespec ms = {0, 1000000};
            ::nanosleep(&ms, nullptr);
        }
        replay_err_tail();
        (void)!::write(2, g_err_drained, drained);
        while ((n = ::read(g_read[1], buf, sizeof(buf))) > 0) (void)!::write(2, buf, static_cast<size_t>(n));
    }
    for (size_t i = 0; i < std::size(kFatalSignals); i++) {
        if (kFatalSignals[i] == sig) ::sigaction(sig, &g_previous[i], nullptr);
    }
    ::raise(sig);
}

void install_fatal_handlers(const int saved[2], const int read[2]) {
    g_err_tail_end = 0;
    for (int i = 0; i < 2; i++) {
        g_saved[i] = saved[i];
        g_read[i] = read[i];
    }
    struct sigaction sa = {};
    sa.sa_handler = on_fatal;
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < std::size(kFatalSignals); i++) ::sigaction(kFatalSignals[i], &sa, &g_previous[i]);
}

void remove_fatal_handlers() {
    for (size_t i = 0; i < std::size(kFatalSignals); i++) ::sigaction(kFatalSignals[i], &g_previous[i], nullptr);
    for (int i = 0; i < 2; i++) {
        g_saved[i] = -1;
        g_read[i] = -1;
    }
}

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

}  // namespace

void restore_screen_on_crash(int fd, const volatile sig_atomic_t* media_images) {
    g_screen_fd = fd;
    g_media_images = media_images;
}

std::unique_ptr<FdCapture> FdCapture::start(OnLines on_lines) {
    std::unique_ptr<FdCapture> c(new FdCapture);
    c->on_lines_ = std::move(on_lines);
    fflush(stdout);
    fflush(stderr);
    if (::pipe(c->stop_) != 0) return nullptr;
    for (int i = 0; i < 2; i++) {
        int p[2];
        c->saved_[i] = ::fcntl(i + 1, F_DUPFD_CLOEXEC, 3);
        if (c->saved_[i] < 0 || ::pipe(p) != 0) return nullptr;
        c->read_[i] = p[0];
        ::fcntl(p[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(p[0], F_SETFL, O_NONBLOCK);
        ::dup2(p[1], i + 1);
        ::close(p[1]);
    }
    install_fatal_handlers(c->saved_, c->read_);
    c->reader_ = std::thread([raw = c.get()] { raw->run(); });
    return c;
}

FdCapture::~FdCapture() {
    if (reader_.joinable()) remove_fatal_handlers();
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < 2; i++) {
        if (saved_[i] >= 0) ::dup2(saved_[i], i + 1);
    }
    if (reader_.joinable()) {
        const char c = 's';
        (void)!::write(stop_[1], &c, 1);
        reader_.join();
    }
    for (int i = 0; i < 2; i++) {
        close_fd(saved_[i]);
        close_fd(read_[i]);
        close_fd(stop_[i]);
    }
}

void FdCapture::run() {
    std::string partial[2];
    bool open[2] = {true, true};
    auto drain = [&](int i) {
        char buf[65536];
        std::string got;
        for (;;) {
            if (i == 1) g_err_reading.store(true);
            const ssize_t n = ::read(read_[i], buf, sizeof(buf));
            if (n > 0) {
                got.append(buf, static_cast<size_t>(n));
                if (i == 1) remember_err(buf, static_cast<size_t>(n));
                if (i == 1) g_err_reading.store(false);
            } else {
                if (i == 1) g_err_reading.store(false);
                if (n == 0) open[i] = false;
                if (n == 0 || errno != EINTR) break;
            }
        }
        partial[i] += got;
        const size_t end = partial[i].rfind('\n');
        if (end == std::string::npos) return;
        on_lines_(i == 1, partial[i].substr(0, end + 1));
        partial[i].erase(0, end + 1);
    };
    auto flush_partials = [&] {
        for (int i = 0; i < 2; i++) {
            if (partial[i].empty()) continue;
            on_lines_(i == 1, partial[i] + "\n");
            partial[i].clear();
        }
    };
    for (;;) {
        pollfd p[3] = {{open[0] ? read_[0] : -1, POLLIN, 0}, {open[1] ? read_[1] : -1, POLLIN, 0}, {stop_[0], POLLIN, 0}};
        const bool pending = !partial[0].empty() || !partial[1].empty();
        const int n = ::poll(p, 3, pending ? kQuietMs : -1);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) {
            flush_partials();
            continue;
        }
        for (int i = 0; i < 2; i++) {
            if (p[i].revents & (POLLIN | POLLHUP)) drain(i);
        }
        if (p[2].revents & POLLIN) {
            for (int i = 0; i < 2; i++) {
                if (open[i]) drain(i);
            }
            flush_partials();
            return;
        }
    }
}

}  // namespace tui::app
