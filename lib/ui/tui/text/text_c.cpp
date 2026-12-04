#include "text_c.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "text.hpp"
#include "utf8.hpp"

namespace {

/* Re-encodes s so every invalid byte becomes U+FFFD. */
std::string sanitize(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t pos = 0; pos < s.size();) {
        const tui::Utf8Char c = tui::decode_utf8(s, pos);
        if (c.cp == 0xFFFD && s.compare(pos, 3, "\xEF\xBF\xBD") != 0) {
            out += "\xEF\xBF\xBD";
        } else {
            out.append(s, pos, c.len);
        }
        pos += c.len;
    }
    return out;
}

void write_out(char* dst, size_t dst_size, const std::string& s) {
    std::memcpy(dst, s.data(), s.size());
    dst[s.size()] = '\0';
}

}  // namespace

extern "C" size_t ui_text_width(const char* s) {
    if (s == nullptr) return 0;
    return static_cast<size_t>(tui::cell_width(s));
}

extern "C" size_t ui_text_truncate(char* dst, size_t dst_size, const char* src,
                                   size_t max_cells, const char* ellipsis) {
    if (dst == nullptr || dst_size == 0) return 0;
    dst[0] = '\0';
    if (src == nullptr) return 0;
    try {
        const std::string clean = sanitize(src);
        const std::string_view mark = ellipsis ? ellipsis : "";
        int cells = static_cast<int>(max_cells);
        std::string out = tui::truncate(clean, cells, tui::Truncate::End, mark);
        while (out.size() > dst_size - 1 && cells > 0) {
            cells = std::min(cells, tui::cell_width(out)) - 1;
            out = tui::truncate(clean, cells, tui::Truncate::End, mark);
        }
        if (out.size() > dst_size - 1) return 0;
        write_out(dst, dst_size, out);
        return static_cast<size_t>(tui::cell_width(out));
    } catch (...) {
        dst[0] = '\0';
        return 0;
    }
}
