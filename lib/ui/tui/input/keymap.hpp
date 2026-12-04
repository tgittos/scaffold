#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "events.hpp"

namespace tui {

/* Chords bound to named actions, per context ("global", "input", ...).
 * Components handle actions, so users rebind keys without touching them. */
class Keymap {
public:
    /* Returns false when the chord does not parse. */
    bool bind(std::string_view context, std::string_view chord, std::string action);
    void unbind(std::string_view context, std::string_view chord);
    /* True when some context binds a chord to `action`. */
    bool has_action(std::string_view action) const;
    std::optional<std::string> lookup(std::string_view context, const KeyEvent& k) const;

    /* "ctrl+j", "alt+b", "shift+tab", "f5", "enter", "space", or one character. */
    static std::optional<KeyEvent> parse_chord(std::string_view chord);

private:
    static std::string canonical(const KeyEvent& k);
    std::map<std::string, std::map<std::string, std::string>, std::less<>> contexts_;
};

}  // namespace tui
