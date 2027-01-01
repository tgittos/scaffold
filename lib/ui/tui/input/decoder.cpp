#include "decoder.hpp"

#include <charconv>

#include "../text/utf8.hpp"

namespace tui {

namespace {

constexpr std::string_view kPasteEnd = "\x1b[201~";

KeyEvent key(KeyCode c, Mods m = {}) { return KeyEvent{c, 0, m, {}}; }

/* The character a shifted printable key inserts, on the US layout:
 * terminals send either the unshifted base code with the shift flag
 * (xterm modifyOtherKeys) or the shifted result itself (Kitty CSI u),
 * so only unshifted bases are remapped. */
char32_t shift_adjusted(char32_t cp, Mods mods) {
    if (!mods.shift) return cp;
    if (cp >= 'a' && cp <= 'z') return cp - 'a' + 'A';
    switch (cp) {
        case '1': return '!';
        case '2': return '@';
        case '3': return '#';
        case '4': return '$';
        case '5': return '%';
        case '6': return '^';
        case '7': return '&';
        case '8': return '*';
        case '9': return '(';
        case '0': return ')';
        case '`': return '~';
        case '-': return '_';
        case '=': return '+';
        case '[': return '{';
        case ']': return '}';
        case ';': return ':';
        case '\'': return '"';
        case ',': return '<';
        case '.': return '>';
        case '/': return '?';
        case '\\': return '|';
        default: return cp;
    }
}

/* The unshifted base of a shifted key, the inverse of shift_adjusted:
 * a terminal may send either spelling, and ch must be the same for both
 * so keymap chords (shift+1, shift+a) match on either. */
char32_t unshifted(char32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp - 'A' + 'a';
    switch (cp) {
        case '!': return '1';
        case '@': return '2';
        case '#': return '3';
        case '$': return '4';
        case '%': return '5';
        case '^': return '6';
        case '&': return '7';
        case '*': return '8';
        case '(': return '9';
        case ')': return '0';
        case '~': return '`';
        case '_': return '-';
        case '+': return '=';
        case '{': return '[';
        case '}': return ']';
        case ':': return ';';
        case '"': return '\'';
        case '<': return ',';
        case '>': return '.';
        case '?': return '/';
        case '|': return '\\';
        default: return cp;
    }
}

/* A Char from a CSI u / modifyOtherKeys sequence: ch keeps the base
 * code point (lower-case for a shifted letter), text holds the bytes
 * the key inserts. Ctrl letters insert nothing. */
KeyEvent char_event(char32_t cp, Mods mods) {
    const char32_t ch = mods.shift ? unshifted(cp) : cp;
    return KeyEvent{KeyCode::Char, ch, mods, mods.ctrl ? std::string() : encode_utf8(shift_adjusted(cp, mods))};
}

Mods mods_from(int param) {
    const int bits = param > 0 ? param - 1 : 0;
    return {(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
}

std::vector<int> numbers(std::string_view s) {
    std::vector<int> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find(';', start);
        if (end == std::string_view::npos) end = s.size();
        std::string_view part = s.substr(start, end - start);
        const size_t colon = part.find(':');
        if (colon != std::string_view::npos) part = part.substr(0, colon);
        int v = 0;
        std::from_chars(part.data(), part.data() + part.size(), v);
        out.push_back(v);
        start = end + 1;
    }
    return out;
}

/* A single byte outside an escape sequence; 0 if it is not a control key. */
std::optional<KeyEvent> control_key(unsigned char b) {
    switch (b) {
        case 0x0D: return key(KeyCode::Enter);
        case 0x09: return key(KeyCode::Tab);
        case 0x7F:
        case 0x08: return key(KeyCode::Backspace);
        case 0x00: return KeyEvent{KeyCode::Char, U' ', {.ctrl = true}, {}};
        default: break;
    }
    if (b >= 0x01 && b <= 0x1A) return KeyEvent{KeyCode::Char, static_cast<char32_t>(U'a' + b - 1), {.ctrl = true}, {}};
    if (b >= 0x1C && b <= 0x1F) {
        static constexpr char32_t kMap[] = {U'\\', U']', U'^', U'_'};
        return KeyEvent{KeyCode::Char, kMap[b - 0x1C], {.ctrl = true}, {}};
    }
    return std::nullopt;
}

std::optional<InputEvent> codepoint_key(int code, Mods mods) {
    const char32_t cp = static_cast<char32_t>(code);
    if (cp == 13) return key(KeyCode::Enter, mods);
    if (cp == 9) return key(KeyCode::Tab, mods);
    if (cp == 127) return key(KeyCode::Backspace, mods);
    if (cp == 27) return key(KeyCode::Escape, mods);
    if (cp < 0x20 || (cp >= 0x80 && cp <= 0x9F) || (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) return std::nullopt;
    return char_event(cp, mods);
}

std::optional<InputEvent> csi_event(std::string_view params, char final, bool& paste_start) {
    if (!params.empty() && params[0] == '<' && (final == 'M' || final == 'm')) {
        const std::vector<int> n = numbers(params.substr(1));
        if (n.size() < 3) return std::nullopt;
        const int b = n[0];
        MouseEvent m;
        m.at = {n[1] - 1, n[2] - 1};
        m.mods = {(b & 4) != 0, (b & 8) != 0, (b & 16) != 0};
        m.button = b & 3;
        if (b & 64) m.kind = (b & 1) ? MouseEvent::WheelDown : MouseEvent::WheelUp;
        else if (b & 32) m.kind = MouseEvent::Move;
        else m.kind = final == 'm' ? MouseEvent::Release : MouseEvent::Press;
        return m;
    }
    /* A primary device attributes reply (CSI ? <params> c, or a bare
     * CSI c) is the one ?-prefixed CSI that is reported; every other
     * private sequence is still dropped. */
    if (final == 'c' &&
        (params.empty() ||
         (params[0] == '?' && params.substr(1).find_first_not_of("0123456789;:") == std::string_view::npos))) {
        return Da1Event{};
    }
    if (params.find_first_not_of("0123456789;:") != std::string_view::npos) return std::nullopt;
    const std::vector<int> n = numbers(params);
    const Mods mods = n.size() > 1 ? mods_from(n[1]) : Mods{};
    switch (final) {
        case 'A': return key(KeyCode::Up, mods);
        case 'B': return key(KeyCode::Down, mods);
        case 'C': return key(KeyCode::Right, mods);
        case 'D': return key(KeyCode::Left, mods);
        case 'H': return key(KeyCode::Home, mods);
        case 'F': return key(KeyCode::End, mods);
        case 'Z': return key(KeyCode::Tab, {.shift = true});
        case 'I': return FocusEvent{true};
        case 'O': return FocusEvent{false};
        case 'u': return codepoint_key(n[0], mods);
        case '~':
            switch (n[0]) {
                /* xterm modifyOtherKeys: CSI 27;<mods>;<code>~ */
                case 27:
                    if (n.size() < 3) return std::nullopt;
                    return codepoint_key(n[2], mods);
                /* xterm modifyOtherKeys level 2: Enter, Tab and Backspace
                 * arrive in this form, with the modifier in n[1]. */
                case 13: return key(KeyCode::Enter, mods);
                case 9: return key(KeyCode::Tab, mods);
                case 127: return key(KeyCode::Backspace, mods);
                case 1:
                case 7: return key(KeyCode::Home, mods);
                case 2: return key(KeyCode::Insert, mods);
                case 3: return key(KeyCode::Delete, mods);
                case 4:
                case 8: return key(KeyCode::End, mods);
                case 5: return key(KeyCode::PageUp, mods);
                case 6: return key(KeyCode::PageDown, mods);
                case 15: return key(KeyCode::F5, mods);
                case 17: return key(KeyCode::F6, mods);
                case 18: return key(KeyCode::F7, mods);
                case 19: return key(KeyCode::F8, mods);
                case 20: return key(KeyCode::F9, mods);
                case 21: return key(KeyCode::F10, mods);
                case 23: return key(KeyCode::F11, mods);
                case 24: return key(KeyCode::F12, mods);
                case 200: paste_start = true; return std::nullopt;
                default:
                    /* modifyOtherKeys level 2 sends modified printable
                     * keys here too, e.g. CSI 97;2~ for Shift+a. */
                    if (n[0] >= 0x20 && n[0] <= 0x7E) return char_event(static_cast<char32_t>(n[0]), mods);
                    return std::nullopt;
            }
        default: return std::nullopt;
    }
}

std::optional<KeyEvent> ss3_key(char c) {
    switch (c) {
        case 'P': return key(KeyCode::F1);
        case 'Q': return key(KeyCode::F2);
        case 'R': return key(KeyCode::F3);
        case 'S': return key(KeyCode::F4);
        case 'A': return key(KeyCode::Up);
        case 'B': return key(KeyCode::Down);
        case 'C': return key(KeyCode::Right);
        case 'D': return key(KeyCode::Left);
        case 'H': return key(KeyCode::Home);
        case 'F': return key(KeyCode::End);
        default: return std::nullopt;
    }
}

/* Length of a complete UTF-8 sequence at s[pos], 0 if it is cut short. */
size_t utf8_length(std::string_view s, size_t pos) {
    const unsigned char b = static_cast<unsigned char>(s[pos]);
    const size_t want = b < 0x80 ? 1 : (b & 0xE0) == 0xC0 ? 2 : (b & 0xF0) == 0xE0 ? 3 : (b & 0xF8) == 0xF0 ? 4 : 1;
    if (pos + want > s.size()) {
        for (size_t i = pos + 1; i < s.size(); i++) {
            if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) return 1;  // invalid: decode as one byte
        }
        return 0;
    }
    return want;
}

/* Index just past the string terminator of the APC/DCS body starting at
 * `start`: ST (ESC \) always, BEL too when allow_bel. npos while incomplete. */
size_t string_end(std::string_view s, size_t start, bool allow_bel) {
    for (size_t i = start; i < s.size(); i++) {
        if (allow_bel && s[i] == '\x07') return i + 1;
        if (s[i] != '\x1b') continue;
        if (i + 1 >= s.size()) return std::string_view::npos;
        if (s[i + 1] == '\\') return i + 2;
        i++;
    }
    return std::string_view::npos;
}

}  // namespace

size_t Decoder::parse_one(size_t pos, bool flush) {
    const std::string_view s(buf_);
    const unsigned char b = static_cast<unsigned char>(s[pos]);

    /* A string dropped as incomplete at the flush timeout still has its
     * terminator on the way: swallow it instead of decoding it as a key. */
    if (swallow_ != Swallow::None) {
        if (b == 0x1B) {
            if (pos + 1 >= s.size()) {
                if (!flush) return 0;  // this ESC may start the ST
                swallow_ = Swallow::None;  // timed out: not a terminator
            } else if (s[pos + 1] == '\\') {
                swallow_ = Swallow::None;
                return 2;
            } else {
                swallow_ = Swallow::None;
            }
        } else if (b == 0x07 && swallow_ == Swallow::Apc) {
            swallow_ = Swallow::None;
            return 1;
        } else {
            swallow_ = Swallow::None;
        }
    }

    if (b == 0x1B) {
        if (pos + 1 >= s.size()) {
            if (!flush) return 0;
            out_.push_back(key(KeyCode::Escape));
            return 1;
        }
        /* ESC ESC is Escape followed by whatever the second ESC starts. */
        if (s[pos + 1] == 0x1B) {
            out_.push_back(key(KeyCode::Escape));
            return 1;
        }
        const char kind = s[pos + 1];
        if (kind == '[') {
            size_t i = pos + 2;
            while (i < s.size() && !(s[i] >= 0x40 && s[i] <= 0x7E)) i++;
            if (i >= s.size()) {
                if (!flush) return 0;
                return s.size() - pos;  // never completed: drop it
            }
            bool paste_start = false;
            if (auto ev = csi_event(s.substr(pos + 2, i - pos - 2), s[i], paste_start)) out_.push_back(*ev);
            if (paste_start) in_paste_ = true;
            return i + 1 - pos;
        }
        if (kind == 'O') {
            if (pos + 2 >= s.size()) {
                if (!flush) return 0;
                out_.push_back(KeyEvent{KeyCode::Char, U'O', {.alt = true}, "O"});
                return 2;
            }
            if (auto k = ss3_key(s[pos + 2])) out_.push_back(*k);
            return 3;
        }
        /* APC (ESC _) and DCS (ESC P) strings run to ST; an APC also ends at
         * BEL. They are terminal replies, never keys. */
        if (kind == '_' || kind == 'P') {
            const bool apc = kind == '_';
            const size_t end = string_end(s, pos + 2, apc);
            if (end == std::string_view::npos) {
                if (!flush) return 0;
                swallow_ = apc ? Swallow::Apc : Swallow::Dcs;
                return s.size() - pos;  // never completed: drop it
            }
            if (apc) {
                const size_t terminator = s[end - 1] == '\x07' ? 1 : 2;
                out_.push_back(ApcEvent{std::string(s.substr(pos + 2, end - terminator - pos - 2))});
            }
            return end - pos;
        }
        /* ESC followed by a key is that key with Alt. */
        const size_t before = out_.size();
        const size_t n = parse_one(pos + 1, flush);
        if (n == 0) return 0;
        if (out_.size() > before) {
            if (auto* k = std::get_if<KeyEvent>(&out_.back())) k->mods.alt = true;
        }
        return n + 1;
    }

    if (auto k = control_key(b)) {
        out_.push_back(*k);
        return 1;
    }
    const size_t len = utf8_length(s, pos);
    if (len == 0) return flush ? s.size() - pos : 0;
    const Utf8Char u = decode_utf8(s, pos);
    KeyEvent k{KeyCode::Char, u.cp, {}, std::string(s.substr(pos, u.len))};
    if (u.cp == 0xFFFD && s.compare(pos, 3, "\xEF\xBF\xBD") != 0) k.text = "\xEF\xBF\xBD";
    out_.push_back(std::move(k));
    return u.len;
}

void Decoder::parse(bool flush) {
    size_t pos = 0;
    while (pos < buf_.size()) {
        if (in_paste_) {
            const size_t end = buf_.find(kPasteEnd, pos);
            if (end == std::string::npos) {
                /* Keep a possible partial terminator for the next feed. */
                const size_t keep = std::min(buf_.size() - pos, kPasteEnd.size() - 1);
                paste_ += buf_.substr(pos, buf_.size() - pos - keep);
                pos = buf_.size() - keep;
                break;
            }
            paste_ += buf_.substr(pos, end - pos);
            out_.push_back(PasteEvent{std::move(paste_)});
            paste_.clear();
            in_paste_ = false;
            pos = end + kPasteEnd.size();
            continue;
        }
        const size_t n = parse_one(pos, flush);
        if (n == 0) break;
        pos += n;
    }
    buf_.erase(0, pos);
}

void Decoder::feed(std::string_view bytes, int64_t now_ms) {
    if (pending_since_ >= 0 && now_ms >= pending_since_ + timeout_) tick(now_ms);
    buf_ += bytes;
    parse(false);
    if (!buf_.empty() && !in_paste_) {
        if (pending_since_ < 0) pending_since_ = now_ms;
    } else {
        pending_since_ = -1;
    }
}

void Decoder::tick(int64_t now_ms) {
    if (pending_since_ < 0 || now_ms < pending_since_ + timeout_) return;
    parse(true);
    pending_since_ = -1;
}

std::vector<InputEvent> Decoder::take() {
    std::vector<InputEvent> out;
    out.swap(out_);
    return out;
}

std::optional<int64_t> Decoder::deadline() const {
    if (pending_since_ < 0) return std::nullopt;
    return pending_since_ + timeout_;
}

}  // namespace tui
