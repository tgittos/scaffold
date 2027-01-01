#include "theme.hpp"

namespace tui {

namespace {

StylePatch fg(uint8_t ansi) { return {.fg = Color::ansi(ansi)}; }

/* Colours match lib/util/ansi_codes.h as used by lib/ui today. */
Theme make_default() {
    const StylePatch dim{.dim = true};
    const StylePatch cyan = fg(6), green = fg(2), yellow = fg(3), red = fg(1), magenta = fg(5);
    return {"default",
            {
                {"text", {}},
                {"dim", dim},
                {"accent", cyan},
                {"success", green},
                {"warning", yellow},
                {"error", red},
                {"thinking", dim},
                {"heading", {.bold = true}},
                {"link", cyan},
                {"code.text", {}},
                {"code.border", dim},
                {"table.border", dim},
                {"prompt", cyan},
                {"user_message_bg", {.bg = Color::rgb(0x37, 0x37, 0x37)}},
                {"selection", {.inverse = true}},
                {"spinner", cyan},
                {"status.left", dim},
                {"status.right", dim},
                {"status.context.warn", yellow},
                {"status.context.critical", red},
                {"syntax.string", green},
                {"syntax.number", magenta},
                {"syntax.comment", dim},
                {"syntax.keyword", {.bold = true}},
            },
            "dark",
            ""};
}

Theme make_mono() {
    Theme t = make_default();
    t.name = "mono";
    for (auto& [name, patch] : t.tokens) {
        patch.fg.reset();
        patch.bg.reset();
    }
    return t;
}

}  // namespace

StylePatch Theme::token(std::string_view token_name) const {
    const auto it = tokens.find(std::string(token_name));
    return it == tokens.end() ? StylePatch{} : it->second;
}

Theme Theme::extended(std::string new_name,
                      const std::unordered_map<std::string, StylePatch>& overrides) const {
    Theme t = *this;
    t.name = std::move(new_name);
    for (const auto& [name, patch] : overrides) t.tokens[name] = patch;
    return t;
}

const Theme& theme_default() {
    static const Theme t = make_default();
    return t;
}

const Theme& theme_mono() {
    static const Theme t = make_mono();
    return t;
}

}  // namespace tui
