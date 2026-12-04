#include "keymap.hpp"

#include <array>
#include <cctype>
#include <utility>

#include "../text/utf8.hpp"

namespace tui {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const std::array<std::pair<std::string_view, KeyCode>, 26> kNames = {{
    {"enter", KeyCode::Enter}, {"tab", KeyCode::Tab}, {"backspace", KeyCode::Backspace},
    {"escape", KeyCode::Escape}, {"up", KeyCode::Up}, {"down", KeyCode::Down},
    {"left", KeyCode::Left}, {"right", KeyCode::Right}, {"home", KeyCode::Home},
    {"end", KeyCode::End}, {"pageup", KeyCode::PageUp}, {"pagedown", KeyCode::PageDown},
    {"insert", KeyCode::Insert}, {"delete", KeyCode::Delete}, {"f1", KeyCode::F1},
    {"f2", KeyCode::F2}, {"f3", KeyCode::F3}, {"f4", KeyCode::F4}, {"f5", KeyCode::F5},
    {"f6", KeyCode::F6}, {"f7", KeyCode::F7}, {"f8", KeyCode::F8}, {"f9", KeyCode::F9},
    {"f10", KeyCode::F10}, {"f11", KeyCode::F11}, {"f12", KeyCode::F12},
}};

}  // namespace

std::optional<KeyEvent> Keymap::parse_chord(std::string_view chord) {
    KeyEvent k;
    while (true) {
        const size_t plus = chord.find('+');
        if (plus == std::string_view::npos || plus + 1 >= chord.size()) break;
        const std::string mod = lower(chord.substr(0, plus));
        if (mod == "ctrl") k.mods.ctrl = true;
        else if (mod == "alt") k.mods.alt = true;
        else if (mod == "shift") k.mods.shift = true;
        else return std::nullopt;
        chord.remove_prefix(plus + 1);
    }
    if (chord.empty()) return std::nullopt;
    const std::string name = lower(chord);
    if (name == "space") {
        k.code = KeyCode::Char;
        k.ch = U' ';
        return k;
    }
    for (const auto& [n, code] : kNames) {
        if (name == n) {
            k.code = code;
            return k;
        }
    }
    const Utf8Char u = decode_utf8(chord, 0);
    if (u.len != chord.size() || u.cp == 0xFFFD) return std::nullopt;
    k.code = KeyCode::Char;
    k.ch = k.mods.ctrl && u.cp < 0x80 ? static_cast<char32_t>(std::tolower(static_cast<int>(u.cp))) : u.cp;
    return k;
}

std::string Keymap::canonical(const KeyEvent& k) {
    return std::to_string(static_cast<int>(k.code)) + ":" + std::to_string(static_cast<uint32_t>(k.ch)) + ":" +
           (k.mods.ctrl ? "c" : "") + (k.mods.alt ? "a" : "") + (k.mods.shift ? "s" : "");
}

bool Keymap::bind(std::string_view context, std::string_view chord, std::string action) {
    const std::optional<KeyEvent> k = parse_chord(chord);
    if (!k) return false;
    contexts_[std::string(context)][canonical(*k)] = std::move(action);
    return true;
}

void Keymap::unbind(std::string_view context, std::string_view chord) {
    const std::optional<KeyEvent> k = parse_chord(chord);
    const auto it = contexts_.find(context);
    if (k && it != contexts_.end()) it->second.erase(canonical(*k));
}

bool Keymap::has_action(std::string_view action) const {
    for (const auto& [context, chords] : contexts_) {
        for (const auto& [chord, bound] : chords) {
            if (bound == action) return true;
        }
    }
    return false;
}

std::optional<std::string> Keymap::lookup(std::string_view context, const KeyEvent& k) const {
    const auto it = contexts_.find(context);
    if (it == contexts_.end()) return std::nullopt;
    KeyEvent probe = k;
    probe.text.clear();
    const auto hit = it->second.find(canonical(probe));
    if (hit == it->second.end()) return std::nullopt;
    return hit->second;
}

}  // namespace tui
