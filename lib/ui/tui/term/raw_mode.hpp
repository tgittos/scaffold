#pragma once

#include <optional>
#include <termios.h>

namespace tui {

/* Terminal-global input modes: xterm modifyOtherKeys level 2 (modified keys,
 * Shift+Enter and Ctrl+letter arrive in CSI ... ~ form instead of being turned
 * into signals by the terminal driver; Root raises those signals itself) and
 * bracketed paste (so pasted line breaks stay text). Unlike the kitty
 * keyboard stack they are not per screen, so every path that hands the
 * terminal back writes kInputModesOff and FullscreenRenderer::enter()
 * re-requests kInputModesOn on resume. Terminals without either extension
 * ignore the sequences. */
inline constexpr char kInputModesOn[] = "\x1b[>4;2m\x1b[?2004h";
inline constexpr char kInputModesOff[] = "\x1b[>4;0m\x1b[?2004l";

/* Puts a terminal into raw input mode with the input modes above for its
 * lifetime: no line buffering, echo or flow control; ISIG stays on so Ctrl-C
 * still raises SIGINT. */
class RawMode {
public:
    static std::optional<RawMode> enter(int fd);
    RawMode(RawMode&& other) noexcept;
    RawMode& operator=(RawMode&&) = delete;
    ~RawMode();

    /* Re-applies the saved raw termios. A job-control shell re-cooks the tty
     * while the stopped job is in the background and does not restore it on
     * fg; the escape-sequence modes come back through
     * FullscreenRenderer::enter(). */
    void resume();

private:
    RawMode(int fd, const termios& saved) : fd_(fd), saved_(saved) {}
    int fd_;
    termios saved_;
};

}  // namespace tui
