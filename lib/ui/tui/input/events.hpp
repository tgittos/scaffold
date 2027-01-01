#pragma once

#include <string>
#include <variant>

#include "../geometry.hpp"

namespace tui {

enum class KeyCode {
    Char, Enter, Tab, Backspace, Escape, Up, Down, Left, Right, Home, End,
    PageUp, PageDown, Insert, Delete, F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
};

struct Mods {
    bool shift = false, alt = false, ctrl = false;
    bool operator==(const Mods&) const = default;
};

/* ch is the code point for KeyCode::Char (lower-case for ctrl letters);
 * text holds the bytes a Char inserts. */
struct KeyEvent {
    KeyCode code = KeyCode::Char;
    char32_t ch = 0;
    Mods mods;
    std::string text;
    bool operator==(const KeyEvent&) const = default;
};

struct PasteEvent {
    std::string text;
    bool operator==(const PasteEvent&) const = default;
};

struct MouseEvent {
    enum Kind { Press, Release, Move, WheelUp, WheelDown } kind = Press;
    int button = 0;
    Point at;
    Mods mods;
    bool operator==(const MouseEvent&) const = default;
};

struct FocusEvent {
    bool gained = true;
    bool operator==(const FocusEvent&) const = default;
};

struct ResizeEvent {
    Size size;
    bool operator==(const ResizeEvent&) const = default;
};

/* An APC string (ESC _ ... ST, or BEL in place of ST): kitty graphics
 * replies and queries arrive this way. payload excludes the introducer
 * and the terminator. */
struct ApcEvent {
    std::string payload;
    bool operator==(const ApcEvent&) const = default;
};

/* A primary device attributes reply (CSI ? ... c). */
struct Da1Event {
    bool operator==(const Da1Event&) const = default;
};

using InputEvent = std::variant<KeyEvent, PasteEvent, MouseEvent, FocusEvent, ResizeEvent, ApcEvent, Da1Event>;

}  // namespace tui
