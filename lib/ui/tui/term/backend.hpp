#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "../geometry.hpp"
#include "../style/style.hpp"

namespace tui {

/* The terminal's cell grid and its pixel size; px_w/px_h are 0 when the
 * terminal does not report them. */
struct CellMetrics {
    int cols = 0, rows = 0, px_w = 0, px_h = 0;
    bool operator==(const CellMetrics&) const = default;
};

/* Where frames are written. One write() per frame. */
struct Backend {
    virtual void write(std::string_view bytes) = 0;
    virtual Size size() const = 0;
    virtual CellMetrics metrics() const = 0;
    virtual TermStyleCaps caps() const = 0;
    virtual ~Backend() = default;
};

/* A terminal file descriptor. The fd is dup()'d so the caller may later
 * redirect the original (stdout capture) without losing the terminal. */
class TtyBackend final : public Backend {
public:
    static std::unique_ptr<TtyBackend> open(int fd, TermStyleCaps caps);
    ~TtyBackend() override;
    TtyBackend(const TtyBackend&) = delete;
    TtyBackend& operator=(const TtyBackend&) = delete;

    void write(std::string_view bytes) override;
    Size size() const override;  // TIOCGWINSZ, then COLUMNS/LINES, then 80x24
    CellMetrics metrics() const override;  // TIOCGWINSZ pixels, else size() with 0 pixels
    TermStyleCaps caps() const override { return caps_; }
    int fd() const { return fd_; }

private:
    TtyBackend(int fd, TermStyleCaps caps) : fd_(fd), caps_(caps) {}
    int fd_;
    TermStyleCaps caps_;
};

/* Records bytes; the size is whatever the test sets. */
class MemoryBackend final : public Backend {
public:
    MemoryBackend(Size s, TermStyleCaps c) : size_(s), metrics_{s.w, s.h, 0, 0}, caps_(c) {}
    void write(std::string_view b) override { bytes += b; }
    Size size() const override { return size_; }
    CellMetrics metrics() const override { return metrics_; }
    TermStyleCaps caps() const override { return caps_; }
    void set_size(Size s) {
        size_ = s;
        metrics_.cols = s.w;
        metrics_.rows = s.h;
    }
    void set_metrics(CellMetrics m) { metrics_ = m; }

    std::string bytes;

private:
    Size size_;
    CellMetrics metrics_;
    TermStyleCaps caps_;
};

}  // namespace tui
