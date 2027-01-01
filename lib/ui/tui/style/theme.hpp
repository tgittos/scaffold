#pragma once

#include <string>
#include <string_view>
#include <unordered_map>

#include "style.hpp"

namespace tui {

/* Named style tokens; components refer to tokens, never to colours. */
struct Theme {
    std::string name;
    std::unordered_map<std::string, StylePatch> tokens;
    std::string scheme = "dark";  // "dark" or "light"; forwarded in media/theme
    std::string background;       // "#rrggbb"; empty is JSON null

    StylePatch token(std::string_view token_name) const;  // unknown → empty patch
    Theme extended(std::string new_name,
                   const std::unordered_map<std::string, StylePatch>& overrides) const;
};

const Theme& theme_default();
const Theme& theme_mono();

}  // namespace tui
