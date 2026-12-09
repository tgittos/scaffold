#include "style.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace tui {

namespace {

constexpr std::array<std::string_view, 8> kNames = {"black", "red", "green", "yellow",
                                                    "blue", "magenta", "cyan", "white"};

/* xterm's default 16-colour palette. */
constexpr std::array<std::array<uint8_t, 3>, 16> kAnsi16 = {{
    {0x00, 0x00, 0x00}, {0xcd, 0x00, 0x00}, {0x00, 0xcd, 0x00}, {0xcd, 0xcd, 0x00},
    {0x00, 0x00, 0xee}, {0xcd, 0x00, 0xcd}, {0x00, 0xcd, 0xcd}, {0xe5, 0xe5, 0xe5},
    {0x7f, 0x7f, 0x7f}, {0xff, 0x00, 0x00}, {0x00, 0xff, 0x00}, {0xff, 0xff, 0x00},
    {0x5c, 0x5c, 0xff}, {0xff, 0x00, 0xff}, {0x00, 0xff, 0xff}, {0xff, 0xff, 0xff},
}};

constexpr std::array<uint8_t, 6> kCubeLevels = {0, 95, 135, 175, 215, 255};

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int distance(int r1, int g1, int b1, int r2, int g2, int b2) {
    return (r1 - r2) * (r1 - r2) + (g1 - g2) * (g1 - g2) + (b1 - b2) * (b1 - b2);
}

int nearest_cube_level(int v) {
    int best = 0;
    for (int i = 1; i < 6; i++) {
        if (std::abs(kCubeLevels[i] - v) < std::abs(kCubeLevels[best] - v)) best = i;
    }
    return best;
}

std::array<uint8_t, 3> rgb_of_256(uint8_t i) {
    if (i < 16) return kAnsi16[i];
    if (i >= 232) {
        const uint8_t v = static_cast<uint8_t>(8 + 10 * (i - 232));
        return {v, v, v};
    }
    const int n = i - 16;
    return {kCubeLevels[n / 36], kCubeLevels[(n / 6) % 6], kCubeLevels[n % 6]};
}

Color rgb_to_256(uint8_t r, uint8_t g, uint8_t b) {
    const int ri = nearest_cube_level(r), gi = nearest_cube_level(g), bi = nearest_cube_level(b);
    const int cube_dist = distance(r, g, b, kCubeLevels[ri], kCubeLevels[gi], kCubeLevels[bi]);

    int grey = 0, grey_dist = std::numeric_limits<int>::max();
    for (int i = 0; i < 24; i++) {
        const int v = 8 + 10 * i;
        const int d = distance(r, g, b, v, v, v);
        if (d < grey_dist) { grey_dist = d; grey = i; }
    }
    if (grey_dist < cube_dist) return Color::idx(static_cast<uint8_t>(232 + grey));
    return Color::idx(static_cast<uint8_t>(16 + 36 * ri + 6 * gi + bi));
}

Color rgb_to_16(uint8_t r, uint8_t g, uint8_t b) {
    int best = 0, best_dist = std::numeric_limits<int>::max();
    for (int i = 0; i < 16; i++) {
        const int d = distance(r, g, b, kAnsi16[i][0], kAnsi16[i][1], kAnsi16[i][2]);
        if (d < best_dist) { best_dist = d; best = i; }
    }
    return Color::ansi(static_cast<uint8_t>(best));
}

void append_color(std::string& codes, const Color& c, bool background) {
    if (!codes.empty()) codes += ';';
    const int base = background ? 40 : 30;
    switch (c.kind) {
        case Color::Default:
            codes += std::to_string(base + 9);
            break;
        case Color::Ansi16:
            codes += std::to_string(c.index < 8 ? base + c.index : base + 60 + c.index - 8);
            break;
        case Color::Ansi256:
            codes += std::to_string(base + 8) + ";5;" + std::to_string(c.index);
            break;
        case Color::Rgb:
            codes += std::to_string(base + 8) + ";2;" + std::to_string(c.r) + ';' +
                     std::to_string(c.g) + ';' + std::to_string(c.b);
            break;
    }
}

void append_code(std::string& codes, int code) {
    if (!codes.empty()) codes += ';';
    codes += std::to_string(code);
}

bool env_set(const char* v) { return v != nullptr && v[0] != '\0'; }

}  // namespace

Style apply(Style base, const StylePatch& p) {
    if (p.fg) base.fg = *p.fg;
    if (p.bg) base.bg = *p.bg;
    if (p.bold) base.bold = *p.bold;
    if (p.dim) base.dim = *p.dim;
    if (p.italic) base.italic = *p.italic;
    if (p.underline) base.underline = *p.underline;
    if (p.inverse) base.inverse = *p.inverse;
    if (p.strikethrough) base.strikethrough = *p.strikethrough;
    return base;
}

std::optional<Color> parse_color(std::string_view s) {
    if (s == "default") return Color{};
    if (s.size() == 7 && s[0] == '#') {
        uint8_t v[3];
        for (int i = 0; i < 3; i++) {
            const int hi = hex_digit(s[1 + 2 * i]), lo = hex_digit(s[2 + 2 * i]);
            if (hi < 0 || lo < 0) return std::nullopt;
            v[i] = static_cast<uint8_t>(hi * 16 + lo);
        }
        return Color::rgb(v[0], v[1], v[2]);
    }
    if (s == "gray" || s == "grey") return Color::ansi(8);
    bool bright = false;
    if (s.starts_with("bright_")) {
        bright = true;
        s.remove_prefix(7);
    }
    for (size_t i = 0; i < kNames.size(); i++) {
        if (s == kNames[i]) return Color::ansi(static_cast<uint8_t>(bright ? i + 8 : i));
    }
    return std::nullopt;
}

TermStyleCaps detect_style_caps(const TermEnv& env) {
    const std::string_view mode = env.override_mode;
    if (mode == "never") return {ColorDepth::None, false};
    if (mode == "16") return {ColorDepth::Ansi16, true};
    if (mode == "256") return {ColorDepth::Ansi256, true};
    if (mode == "truecolor") return {ColorDepth::TrueColor, true};
    if (!env.is_tty || (env.term != nullptr && std::strcmp(env.term, "dumb") == 0)) {
        return {ColorDepth::None, false};
    }
    if (env_set(env.no_color)) return {ColorDepth::None, true};
    if (env.colorterm != nullptr &&
        (std::strcmp(env.colorterm, "truecolor") == 0 || std::strcmp(env.colorterm, "24bit") == 0)) {
        return {ColorDepth::TrueColor, true};
    }
    if (env.term != nullptr && std::strstr(env.term, "256color") != nullptr) {
        return {ColorDepth::Ansi256, true};
    }
    return {ColorDepth::Ansi16, true};
}

Color degrade(Color c, ColorDepth d) {
    switch (d) {
        case ColorDepth::TrueColor:
            return c;
        case ColorDepth::None:
            return Color{};
        case ColorDepth::Ansi256:
            return c.kind == Color::Rgb ? rgb_to_256(c.r, c.g, c.b) : c;
        case ColorDepth::Ansi16:
            if (c.kind == Color::Rgb) return rgb_to_16(c.r, c.g, c.b);
            if (c.kind == Color::Ansi256) {
                if (c.index < 16) return Color::ansi(c.index);
                const auto rgb = rgb_of_256(c.index);
                return rgb_to_16(rgb[0], rgb[1], rgb[2]);
            }
            return c;
    }
    return c;
}

namespace {

/* The nearest of 16 palette colours to a shaded background is a solid
 * block, often the text colour itself, so it is dropped instead. */
Color degrade_bg(Color c, ColorDepth d) {
    const bool beyond_16 = c.kind == Color::Rgb || (c.kind == Color::Ansi256 && c.index >= 16);
    return d == ColorDepth::Ansi16 && beyond_16 ? Color{} : degrade(c, d);
}

}  // namespace

void append_sgr(std::string& out, const Style& from_in, const Style& to_in, TermStyleCaps caps) {
    if (!caps.attributes) return;
    Style from = from_in, to = to_in;
    from.fg = degrade(from.fg, caps.depth);
    from.bg = degrade_bg(from.bg, caps.depth);
    to.fg = degrade(to.fg, caps.depth);
    to.bg = degrade_bg(to.bg, caps.depth);
    if (from == to) return;

    const bool attr_off = (from.bold && !to.bold) || (from.dim && !to.dim) ||
                          (from.italic && !to.italic) || (from.underline && !to.underline) ||
                          (from.inverse && !to.inverse) || (from.strikethrough && !to.strikethrough);
    const bool colour_off = (from.fg.kind != Color::Default && to.fg.kind == Color::Default) ||
                            (from.bg.kind != Color::Default && to.bg.kind == Color::Default);
    const bool reset = attr_off || colour_off;
    const Style base = reset ? Style{} : from;

    std::string codes;
    if (reset) codes = "0";
    if (to.bold && !base.bold) append_code(codes, 1);
    if (to.dim && !base.dim) append_code(codes, 2);
    if (to.italic && !base.italic) append_code(codes, 3);
    if (to.underline && !base.underline) append_code(codes, 4);
    if (to.inverse && !base.inverse) append_code(codes, 7);
    if (to.strikethrough && !base.strikethrough) append_code(codes, 9);
    if (to.fg != base.fg) append_color(codes, to.fg, false);
    if (to.bg != base.bg) append_color(codes, to.bg, true);

    out += "\x1b[";
    out += codes;
    out += 'm';
}

}  // namespace tui
