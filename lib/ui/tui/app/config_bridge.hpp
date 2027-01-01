#pragma once

#include <string_view>

#include "../input/keymap.hpp"
#include "../style/theme.hpp"

namespace tui::app {

/* A built-in theme ("default", "mono"), else home/themes/<name>.json:
 * {"extends": "<theme>", "tokens": {"<token>": "<colour>" | 0-255 |
 * {"fg", "bg", "bold", "dim", "italic", "underline", "inverse",
 * "strikethrough"}}, "scheme": "dark" | "light", "background": "#rrggbb" | null}.
 * A file that cannot be used warns and yields the default theme. */
Theme load_theme(std::string_view name, std::string_view home);

/* {"<context>": {"<chord>": "<action>" | null}}: a string rebinds, null
 * unbinds. A binding naming an action no context binds warns and is skipped. */
void apply_keybindings(Keymap& k, std::string_view json);

}  // namespace tui::app
