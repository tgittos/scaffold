#include "history.hpp"

#include <cstdio>
#include <readline/history.h>

namespace tui {

namespace {

std::string escape(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

std::string unescape(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == '\\' || s[i + 1] == 'n')) {
            out += s[++i] == 'n' ? '\n' : '\\';
        } else {
            out += s[i];
        }
    }
    return out;
}

}  // namespace

History::History() { using_history(); }

History& History::instance() {
    static History h;
    return h;
}

bool History::load(const std::string& path) { return read_history(path.c_str()) == 0; }

bool History::save(const std::string& path) const { return write_history(path.c_str()) == 0; }

void History::add(std::string_view entry) {
    const std::string line = escape(entry);
    add_history(line.c_str());
}

void History::clear() { clear_history(); }

size_t History::size() const { return history_length > 0 ? static_cast<size_t>(history_length) : 0; }

std::string History::at(size_t i) const {
    HIST_ENTRY* e = history_get(history_base + static_cast<int>(i));
    return e && e->line ? unescape(e->line) : std::string();
}

std::optional<size_t> History::search_back(std::string_view needle, size_t from) const {
    const size_t n = size();
    if (n == 0) return std::nullopt;
    for (size_t i = std::min(from, n - 1) + 1; i-- > 0;) {
        if (at(i).find(needle) != std::string::npos) return i;
    }
    return std::nullopt;
}

}  // namespace tui
