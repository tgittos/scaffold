#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace tui {

struct Color {
    enum Kind : uint8_t { Default, Ansi16, Ansi256, Rgb } kind = Default;
    uint8_t index = 0, r = 0, g = 0, b = 0;

    static Color ansi(uint8_t i) { return {Ansi16, i, 0, 0, 0}; }
    static Color idx(uint8_t i) { return {Ansi256, i, 0, 0, 0}; }
    static Color rgb(uint8_t r, uint8_t g, uint8_t b) { return {Rgb, 0, r, g, b}; }
    bool operator==(const Color&) const = default;
};

struct Style {
    Color fg, bg;
    bool bold = false, dim = false, italic = false, underline = false,
         inverse = false, strikethrough = false;
    bool operator==(const Style&) const = default;
};

/* Partial style: unset fields leave the base unchanged. Theme tokens and
 * component props are patches applied over the inherited style. */
struct StylePatch {
    std::optional<Color> fg, bg;
    std::optional<bool> bold, dim, italic, underline, inverse, strikethrough;
    bool operator==(const StylePatch&) const = default;
};

Style apply(Style base, const StylePatch& p);

/* "#rrggbb", "default", a colour name ("red", "bright_cyan", "gray"). */
std::optional<Color> parse_color(std::string_view s);

enum class ColorDepth { None, Ansi16, Ansi256, TrueColor };

struct TermStyleCaps {
    ColorDepth depth = ColorDepth::None;
    bool attributes = false;
    bool operator==(const TermStyleCaps&) const = default;
};

struct TermEnv {
    bool is_tty;
    const char* no_color;
    const char* term;
    const char* colorterm;
    std::string_view override_mode;  // "", "auto", "never", "16", "256", "truecolor"
};

TermStyleCaps detect_style_caps(const TermEnv& env);

/* Nearest colour representable at depth d (Default at None). */
Color degrade(Color c, ColorDepth d);

/* Appends the shortest SGR sequence that turns `from` into `to` under caps. */
void append_sgr(std::string& out, const Style& from, const Style& to, TermStyleCaps caps);

}  // namespace tui
