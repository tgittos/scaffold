#include "cluster.hpp"

#include "utf8.hpp"
#include "width.hpp"

namespace tui {

namespace {

constexpr char kEsc = '\x1b';

bool is_control(char32_t cp) { return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F); }
bool is_regional_indicator(char32_t cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }
bool is_emoji_modifier(char32_t cp) { return cp >= 0x1F3FB && cp <= 0x1F3FF; }

size_t escape_length(std::string_view s, size_t pos) {
    size_t i = pos + 1;
    if (i >= s.size()) return 1;
    /* A non-ASCII byte is never part of an escape: it starts text, so a
     * malformed sequence ends before it instead of swallowing it. */
    if (static_cast<unsigned char>(s[i]) >= 0x80) return 1;
    const char kind = s[i++];
    if (kind == '[') {
        while (i < s.size()) {
            const unsigned char b = static_cast<unsigned char>(s[i]);
            if (b >= 0x80) break;
            i++;
            if (b >= 0x40 && b <= 0x7E) break;
        }
    } else if (kind == ']') {
        while (i < s.size()) {
            if (s[i] == '\x07') { i++; break; }
            if (s[i] == kEsc && i + 1 < s.size() && s[i + 1] == '\\') { i += 2; break; }
            i++;
        }
    }
    return i - pos;
}

}  // namespace

Cluster next_cluster(std::string_view s, size_t pos) noexcept {
    if (s[pos] == kEsc) return {pos, escape_length(s, pos), 0};

    const Utf8Char base = decode_utf8(s, pos);
    size_t end = pos + base.len;
    if (is_control(base.cp)) return {pos, base.len, 0};

    const bool pictographic = is_extended_pictographic(base.cp);
    int width = codepoint_width(base.cp);

    if (is_regional_indicator(base.cp) && end < s.size()) {
        const Utf8Char next = decode_utf8(s, end);
        if (is_regional_indicator(next.cp)) {
            end += next.len;
            width = 2;
        }
    }

    while (end < s.size() && s[end] != kEsc) {
        const Utf8Char next = decode_utf8(s, end);
        if (next.cp == 0xFE0F) {
            if (pictographic) width = 2;
        } else if (next.cp == 0xFE0E) {
            if (pictographic) width = 1;
        } else if (next.cp == 0x200D) {
            end += next.len;
            if (end < s.size()) {
                const Utf8Char joined = decode_utf8(s, end);
                if (is_extended_pictographic(joined.cp)) end += joined.len;
            }
            continue;
        } else if (!(pictographic && is_emoji_modifier(next.cp)) &&
                   (is_control(next.cp) || codepoint_width(next.cp) != 0)) {
            break;
        }
        end += next.len;
    }

    return {pos, end - pos, width};
}

}  // namespace tui
