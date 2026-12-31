#include "config_bridge.hpp"

#include <cJSON.h>

#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "ui.h"

namespace tui::app {

namespace {

constexpr int kMaxExtends = 8;

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

Json parse(std::string_view text) { return Json(cJSON_ParseWithLength(text.data(), text.size()), cJSON_Delete); }

std::optional<Color> color_of(const cJSON* v) {
    if (cJSON_IsString(v)) return parse_color(v->valuestring);
    if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= 255 && v->valuedouble == v->valueint) {
        return Color::idx(static_cast<uint8_t>(v->valueint));
    }
    return std::nullopt;
}

std::optional<StylePatch> patch_of(const cJSON* v) {
    if (!cJSON_IsObject(v)) {
        const std::optional<Color> c = color_of(v);
        if (!c) return std::nullopt;
        return StylePatch{.fg = c};
    }
    StylePatch p;
    for (const auto& [key, field] : {std::pair{"fg", &p.fg}, std::pair{"bg", &p.bg}}) {
        const cJSON* c = cJSON_GetObjectItemCaseSensitive(v, key);
        if (!c) continue;
        *field = color_of(c);
        if (!*field) return std::nullopt;
    }
    const std::pair<const char*, std::optional<bool>*> flags[] = {
        {"bold", &p.bold},       {"dim", &p.dim},         {"italic", &p.italic},
        {"underline", &p.underline}, {"inverse", &p.inverse}, {"strikethrough", &p.strikethrough},
    };
    for (const auto& [key, field] : flags) {
        const cJSON* b = cJSON_GetObjectItemCaseSensitive(v, key);
        if (!b) continue;
        if (!cJSON_IsBool(b)) return std::nullopt;
        *field = cJSON_IsTrue(b);
    }
    return p;
}

bool valid_background(std::string_view s) {
    if (s.size() != 7 || s[0] != '#') return false;
    for (size_t i = 1; i < 7; i++) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

/* Fills `out` or returns the reason it could not. */
std::optional<std::string> resolve(std::string_view name, std::string_view home, int depth, Theme& out) {
    if (name == "default") return out = theme_default(), std::nullopt;
    if (name == "mono") return out = theme_mono(), std::nullopt;
    if (depth > kMaxExtends) return "extends nests too deeply";
    const std::string rel = "themes/" + std::string(name) + ".json";
    std::ifstream f(std::string(home) + "/" + rel);
    if (!f) return "cannot read " + rel;
    std::stringstream text;
    text << f.rdbuf();
    const Json json = parse(text.str());
    if (!cJSON_IsObject(json.get())) return "invalid JSON in " + rel;
    const cJSON* extends = cJSON_GetObjectItemCaseSensitive(json.get(), "extends");
    Theme base;
    if (extends && !cJSON_IsString(extends)) return "extends must be a theme name";
    if (auto err = resolve(extends ? extends->valuestring : "default", home, depth + 1, base)) return err;
    std::unordered_map<std::string, StylePatch> overrides;
    const cJSON* tokens = cJSON_GetObjectItemCaseSensitive(json.get(), "tokens");
    if (tokens && !cJSON_IsObject(tokens)) return "tokens must be an object";
    const cJSON* t = nullptr;
    cJSON_ArrayForEach(t, tokens) {
        const std::optional<StylePatch> p = patch_of(t);
        if (!p) return std::string("invalid colour for ") + t->string;
        overrides[t->string] = *p;
    }
    const cJSON* scheme = cJSON_GetObjectItemCaseSensitive(json.get(), "scheme");
    if (scheme) {
        if (!cJSON_IsString(scheme) ||
            (std::string_view(scheme->valuestring) != "dark" && std::string_view(scheme->valuestring) != "light"))
            return "scheme must be \"dark\" or \"light\"";
    }
    const cJSON* background = cJSON_GetObjectItemCaseSensitive(json.get(), "background");
    if (background && !cJSON_IsNull(background) &&
        (!cJSON_IsString(background) || !valid_background(background->valuestring)))
        return "background must be \"#rrggbb\" or null";
    out = base.extended(std::string(name), overrides);
    if (scheme) out.scheme = scheme->valuestring;
    if (background) out.background = cJSON_IsNull(background) ? std::string() : std::string(background->valuestring);
    return std::nullopt;
}

}  // namespace

Theme load_theme(std::string_view name, std::string_view home) {
    Theme t;
    if (const auto err = resolve(name, home, 0, t)) {
        const std::string n(name);
        ui_notice(UI_WARN, "Theme %s: %s; using default", n.c_str(), err->c_str());
        return theme_default();
    }
    return t;
}

void apply_keybindings(Keymap& k, std::string_view json) {
    const Json root = parse(json);
    if (!cJSON_IsObject(root.get())) {
        ui_notice(UI_WARN, "Keybindings: invalid JSON; using defaults");
        return;
    }
    const cJSON* context = nullptr;
    cJSON_ArrayForEach(context, root.get()) {
        if (!cJSON_IsObject(context)) {
            ui_notice(UI_WARN, "Keybindings %s: must be an object of chord to action", context->string);
            continue;
        }
        const cJSON* binding = nullptr;
        cJSON_ArrayForEach(binding, context) {
            const char* chord = binding->string;
            if (cJSON_IsNull(binding)) {
                k.unbind(context->string, chord);
            } else if (!cJSON_IsString(binding) || !k.has_action(binding->valuestring)) {
                ui_notice(UI_WARN, "Keybinding %s %s: unknown action %s", context->string, chord,
                          cJSON_IsString(binding) ? binding->valuestring : "(not a string)");
            } else if (!k.bind(context->string, chord, binding->valuestring)) {
                ui_notice(UI_WARN, "Keybinding %s %s: invalid chord", context->string, chord);
            }
        }
    }
}

}  // namespace tui::app
