#include "ansi.hpp"

#include <charconv>
#include <optional>

#include "cluster.hpp"
#include "utf8.hpp"

namespace tui {

namespace {

constexpr int kTabStop = 8;

constexpr int kInvalid = -1;

/* One ';'-separated parameter with its ':' sub-parameters. A value that is
 * not a number below 65536 is kInvalid; an empty value is 0. */
using Param = std::vector<int>;

int parse_value(std::string_view v) {
    if (v.empty()) return 0;
    int out = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
    if (ec != std::errc{} || end != v.data() + v.size() || out > 65535) return kInvalid;
    return out;
}

std::vector<Param> parse_params(std::string_view body) {
    std::vector<Param> params;
    size_t start = 0;
    while (start <= body.size()) {
        size_t end = body.find(';', start);
        if (end == std::string_view::npos) end = body.size();
        const std::string_view group = body.substr(start, end - start);
        Param p;
        size_t sub = 0;
        while (sub <= group.size()) {
            size_t colon = group.find(':', sub);
            if (colon == std::string_view::npos) colon = group.size();
            p.push_back(parse_value(group.substr(sub, colon - sub)));
            sub = colon + 1;
        }
        params.push_back(std::move(p));
        start = end + 1;
    }
    return params;
}

bool byte_value(int v) { return v >= 0 && v <= 255; }

/* Colour from values in either "5;n" / "2;r;g;b" order (after the 38/48/58
 * code); empty when malformed or out of range. */
std::optional<Color> colour_from(const std::vector<int>& v) {
    if (v.size() >= 2 && v[0] == 5 && byte_value(v[1])) return Color::idx(static_cast<uint8_t>(v[1]));
    if (v.size() >= 4 && v[0] == 2 && byte_value(v[1]) && byte_value(v[2]) && byte_value(v[3])) {
        return Color::rgb(static_cast<uint8_t>(v[1]), static_cast<uint8_t>(v[2]), static_cast<uint8_t>(v[3]));
    }
    return std::nullopt;
}

/* Extended colour for 38/48/58 at params[i]. Colon form keeps everything in
 * one parameter ("38:2::r:g:b", the empty field being the colour space);
 * semicolon form consumes the following parameters. */
std::optional<Color> extended_colour(const std::vector<Param>& params, size_t& i) {
    const Param& p = params[i];
    if (p.size() > 1) {
        std::vector<int> v(p.begin() + 1, p.end());
        if (v.size() == 5 && v[0] == 2) v.erase(v.begin() + 1);
        return colour_from(v);
    }
    std::vector<int> v;
    if (i + 1 < params.size()) {
        const int kind = params[i + 1][0];
        const size_t count = kind == 5 ? 2 : kind == 2 ? 4 : 1;
        for (size_t k = 1; k <= count && i + k < params.size(); k++) v.push_back(params[i + k][0]);
        i += v.size();
    }
    return colour_from(v);
}

void apply_sgr(std::string_view body, Style& st) {
    const std::vector<Param> p = parse_params(body);
    for (size_t i = 0; i < p.size(); i++) {
        const int code = p[i][0];
        if (code == kInvalid) continue;
        if (code == 38 || code == 48 || code == 58) {
            const std::optional<Color> c = extended_colour(p, i);
            if (c && code == 38) st.fg = *c;
            if (c && code == 48) st.bg = *c;
            continue;
        }
        if (code == 4 && p[i].size() > 1) {
            st.underline = p[i][1] > 0;
            continue;
        }
        if (code == 0) st = Style{};
        else if (code == 1) st.bold = true;
        else if (code == 2) st.dim = true;
        else if (code == 3) st.italic = true;
        else if (code == 4) st.underline = true;
        else if (code == 7) st.inverse = true;
        else if (code == 9) st.strikethrough = true;
        else if (code == 22) st.bold = st.dim = false;
        else if (code == 23) st.italic = false;
        else if (code == 24) st.underline = false;
        else if (code == 27) st.inverse = false;
        else if (code == 29) st.strikethrough = false;
        else if (code >= 30 && code <= 37) st.fg = Color::ansi(static_cast<uint8_t>(code - 30));
        else if (code == 39) st.fg = Color{};
        else if (code >= 40 && code <= 47) st.bg = Color::ansi(static_cast<uint8_t>(code - 40));
        else if (code == 49) st.bg = Color{};
        else if (code >= 90 && code <= 97) st.fg = Color::ansi(static_cast<uint8_t>(code - 90 + 8));
        else if (code >= 100 && code <= 107) st.bg = Color::ansi(static_cast<uint8_t>(code - 100 + 8));
    }
}

/* SGR is "ESC [ <params> m" with only digits, ';' and ':' as parameters. */
bool sgr_body(std::string_view esc, std::string_view& body) {
    if (esc.size() < 3 || esc[1] != '[' || esc.back() != 'm') return false;
    body = esc.substr(2, esc.size() - 3);
    return body.find_first_not_of("0123456789;:") == std::string_view::npos;
}

}  // namespace

std::vector<Span> ingest_ansi(std::string_view s, Style& state) {
    std::vector<Span> spans;
    int column = 0;
    auto emit = [&](std::string_view text, int width) {
        if (spans.empty() || !(spans.back().style == state)) spans.push_back({"", state});
        spans.back().text += text;
        column += width;
    };

    for (size_t pos = 0; pos < s.size();) {
        const Cluster c = next_cluster(s, pos);
        const std::string_view piece = s.substr(pos, c.len);
        pos += c.len;

        if (piece[0] == '\x1b') {
            std::string_view body;
            if (sgr_body(piece, body)) apply_sgr(body, state);
        } else if (piece == "\n") {
            emit(piece, 0);
            column = 0;
        } else if (piece == "\t") {
            const int spaces = kTabStop - column % kTabStop;
            emit(std::string(static_cast<size_t>(spaces), ' '), spaces);
        } else if (const char32_t cp = decode_utf8(piece, 0).cp; cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) {
            continue;
        } else {
            std::string clean;
            for (size_t i = 0; i < piece.size();) {
                const Utf8Char u = decode_utf8(piece, i);
                if (u.cp == 0xFFFD && piece.compare(i, 3, "\xEF\xBF\xBD") != 0) clean += "\xEF\xBF\xBD";
                else clean.append(piece, i, u.len);
                i += u.len;
            }
            emit(clean, c.width);
        }
    }
    return spans;
}

}  // namespace tui
