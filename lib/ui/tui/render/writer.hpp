#pragma once

#include <string>
#include <string_view>

#include "../style/style.hpp"

namespace tui {

/* Builds one frame of escape output. Emits only the closed subset of
 * sequences the renderers are allowed to use; style changes are minimal
 * transitions from the current style. */
class Writer {
public:
    explicit Writer(TermStyleCaps caps) : caps_(caps) {}

    std::string& out() { return out_; }

    void up(int n);
    void down(int n);
    void col(int c);            // 0-based column
    void to(int row, int col);  // 0-based, absolute
    void cr() { out_ += '\r'; }
    void lf() { out_ += '\n'; }
    void clear_eol() { out_ += "\x1b[K"; }
    void clear_eos() { out_ += "\x1b[J"; }
    void style(const Style& s);
    void reset() { style(Style{}); }
    void text(std::string_view t) { out_ += t; }
    void cursor(bool visible) { out_ += visible ? "\x1b[?25h" : "\x1b[?25l"; }
    void sync(bool begin) { out_ += begin ? "\x1b[?2026h" : "\x1b[?2026l"; }

private:
    TermStyleCaps caps_;
    Style current_;
    std::string out_;
};

}  // namespace tui
