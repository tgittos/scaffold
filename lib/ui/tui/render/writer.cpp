#include "writer.hpp"

namespace tui {

void Writer::up(int n) {
    if (n > 0) out_ += "\x1b[" + std::to_string(n) + "A";
}

void Writer::down(int n) {
    if (n > 0) out_ += "\x1b[" + std::to_string(n) + "B";
}

void Writer::col(int c) { out_ += "\x1b[" + std::to_string(c + 1) + "G"; }

void Writer::to(int row, int col) {
    out_ += "\x1b[" + std::to_string(row + 1) + ";" + std::to_string(col + 1) + "H";
}

void Writer::style(const Style& s) {
    append_sgr(out_, current_, s, caps_);
    current_ = s;
}

}  // namespace tui
