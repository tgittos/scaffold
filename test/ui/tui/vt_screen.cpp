#include "vt_screen.hpp"

#include <algorithm>
#include <charconv>
#include <optional>

#include "ui/tui/text/ansi.hpp"
#include "ui/tui/text/cluster.hpp"

namespace tui::test {

namespace {

std::vector<int> numbers(std::string_view params) {
    std::vector<int> out;
    size_t start = 0;
    while (start <= params.size()) {
        size_t end = params.find(';', start);
        if (end == std::string_view::npos) end = params.size();
        int v = 0;
        std::from_chars(params.data() + start, params.data() + end, v);
        out.push_back(v);
        start = end + 1;
    }
    return out;
}

int arg(const std::vector<int>& n, size_t i, int fallback) {
    return i < n.size() && n[i] != 0 ? n[i] : fallback;
}

struct StringEnd {
    size_t next = 0;      // just past the terminator
    size_t body_len = 0;  // body bytes before the terminator
};

/* The terminator of the APC/DCS body at b[pos]: ST (ESC \) always, BEL too for
 * APC. Nullopt while the string is still open. */
std::optional<StringEnd> string_end(std::string_view b, size_t pos, char kind) {
    for (size_t i = pos; i < b.size(); i++) {
        if (kind == '_' && b[i] == '\x07') return StringEnd{i + 1, i - pos};
        if (b[i] != '\x1b') continue;
        if (i + 1 >= b.size()) return std::nullopt;
        if (b[i + 1] == '\\') return StringEnd{i + 2, i - pos};
        i++;
    }
    return std::nullopt;
}

}  // namespace

std::string ApcGraphics::param(std::string_view key) const {
    for (const auto& [k, v] : params) {
        if (k == key) return v;
    }
    return {};
}

bool ApcGraphics::has(std::string_view key) const {
    for (const auto& [k, v] : params) {
        if (k == key) return true;
    }
    return false;
}

VtScreen::VtScreen(int cols, int rows) : cols_(cols), rows_(rows) {
    main_ = blank_grid();
    alt_grid_ = blank_grid();
}

VtScreen::Grid VtScreen::blank_grid() const {
    return Grid(static_cast<size_t>(rows_), std::vector<Cell>(static_cast<size_t>(cols_)));
}

void VtScreen::resize(int cols, int rows) {
    /* Like xterm: when the screen gets shorter, rows above the cursor move
     * into scrollback so the cursor row stays on screen. */
    const int shift = std::max(0, cursor_.y - (rows - 1));
    for (int i = 0; i < shift; i++) {
        std::string top;
        for (const Cell& c : main_.front()) {
            if (!c.cont) top += c.ch;
        }
        top.erase(top.find_last_not_of(' ') + 1);
        if (!alt_) scrollback_.push_back(top);
        main_.erase(main_.begin());
        main_.emplace_back(static_cast<size_t>(cols_));
    }
    cursor_.y -= shift;
    for (Grid* g : {&main_, &alt_grid_}) {
        g->resize(static_cast<size_t>(rows), std::vector<Cell>(static_cast<size_t>(cols)));
        for (auto& r : *g) r.resize(static_cast<size_t>(cols));
    }
    cols_ = cols;
    rows_ = rows;
    cursor_.x = std::min(cursor_.x, cols_ - 1);
    cursor_.y = std::min(cursor_.y, rows_ - 1);
    pending_wrap_ = false;
}

std::string VtScreen::row(int y) const {
    std::string out;
    for (const Cell& c : grid()[static_cast<size_t>(y)]) {
        if (!c.cont) out += c.ch;
    }
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

Style VtScreen::style_at(int x, int y) const {
    return grid()[static_cast<size_t>(y)][static_cast<size_t>(x)].style;
}

void VtScreen::line_feed() {
    if (cursor_.y < rows_ - 1) {
        cursor_.y++;
        return;
    }
    Grid& g = grid();
    if (!alt_) {
        std::string top;
        for (const Cell& c : g.front()) {
            if (!c.cont) top += c.ch;
        }
        top.erase(top.find_last_not_of(' ') + 1);
        scrollback_.push_back(top);
    }
    g.erase(g.begin());
    g.emplace_back(static_cast<size_t>(cols_));
}

void VtScreen::erase_cells(int y, int from, int to) {
    auto& r = grid()[static_cast<size_t>(y)];
    for (int x = std::max(0, from); x < std::min(to, cols_); x++) r[static_cast<size_t>(x)] = Cell{};
}

void VtScreen::record_apc(std::string_view body) {
    if (body.empty() || body.front() != 'G') return;
    body.remove_prefix(1);
    ApcGraphics g;
    g.cursor = cursor_;
    const size_t semi = body.find(';');
    const std::string_view control = body.substr(0, semi);
    if (semi != std::string_view::npos) g.payload_len = body.size() - semi - 1;
    size_t start = 0;
    while (start <= control.size()) {
        const size_t comma = control.find(',', start);
        const std::string_view part = control.substr(start, comma == std::string_view::npos ? comma : comma - start);
        const size_t eq = part.find('=');
        if (eq != std::string_view::npos) {
            const std::string key(part.substr(0, eq));
            const std::string value(part.substr(eq + 1));
            if (key == "a") g.action = value;
            g.params.emplace_back(key, value);
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    apc_graphics_.push_back(std::move(g));
}

void VtScreen::put(std::string_view cluster, int width) {
    if (pending_wrap_ || (width == 2 && cursor_.x == cols_ - 1)) {
        cursor_.x = 0;
        line_feed();
        pending_wrap_ = false;
    }
    auto& r = grid()[static_cast<size_t>(cursor_.y)];
    const size_t x = static_cast<size_t>(cursor_.x);
    if (r[x].cont && x > 0) r[x - 1] = Cell{};
    if (!r[x].cont && x + 1 < r.size() && r[x + 1].cont) r[x + 1] = Cell{};
    r[x] = Cell{std::string(cluster), style_, false};
    if (width == 2 && x + 1 < r.size()) r[x + 1] = Cell{"", style_, true};
    if (cursor_.x + width >= cols_) {
        cursor_.x = cols_ - 1;
        pending_wrap_ = true;
    } else {
        cursor_.x += width;
    }
}

void VtScreen::private_mode(std::string_view params, char final) {
    const bool on = final == 'h';
    if (final != 'h' && final != 'l') {
        errors_.push_back("unsupported private CSI ?" + std::string(params) + final);
        return;
    }
    if (params == "25") {
        cursor_visible_ = on;
    } else if (params == "1049") {
        if (on && !alt_) {
            saved_main_cursor_ = cursor_;
            alt_grid_ = blank_grid();
            alt_ = true;
        } else if (!on && alt_) {
            alt_ = false;
            cursor_ = saved_main_cursor_;
        }
    } else if (params == "1002;1006") {
        mouse_ = on;
    } else if (params != "2026" && params != "2004" && params != "1004") {
        errors_.push_back("unsupported private mode ?" + std::string(params));
    }
}

void VtScreen::csi(std::string_view params, char final) {
    if (!params.empty() && params[0] == '?') {
        private_mode(params.substr(1), final);
        return;
    }
    if (final == 'u' && (params == ">1" || params == "<")) {
        int& depth = alt_ ? alt_kitty_ : main_kitty_;
        depth = params == "<" ? std::max(0, depth - 1) : depth + 1;
        return;
    }
    const std::vector<int> n = numbers(params);
    pending_wrap_ = false;
    switch (final) {
        case 'A': cursor_.y = std::max(0, cursor_.y - arg(n, 0, 1)); break;
        case 'B': cursor_.y = std::min(rows_ - 1, cursor_.y + arg(n, 0, 1)); break;
        case 'C': cursor_.x = std::min(cols_ - 1, cursor_.x + arg(n, 0, 1)); break;
        case 'D': cursor_.x = std::max(0, cursor_.x - arg(n, 0, 1)); break;
        case 'G': cursor_.x = std::clamp(arg(n, 0, 1) - 1, 0, cols_ - 1); break;
        case 'H':
            cursor_.y = std::clamp(arg(n, 0, 1) - 1, 0, rows_ - 1);
            cursor_.x = std::clamp(arg(n, 1, 1) - 1, 0, cols_ - 1);
            break;
        case 'J':
            if (n[0] != 0) { errors_.push_back("unsupported CSI " + std::string(params) + "J"); break; }
            erase_cells(cursor_.y, cursor_.x, cols_);
            for (int y = cursor_.y + 1; y < rows_; y++) erase_cells(y, 0, cols_);
            break;
        case 'K':
            if (n[0] != 0) { errors_.push_back("unsupported CSI " + std::string(params) + "K"); break; }
            erase_cells(cursor_.y, cursor_.x, cols_);
            break;
        case 'm': {
            const std::string seq = "\x1b[" + std::string(params) + "m";
            ingest_ansi(seq, style_);
            break;
        }
        /* A primary device attributes request (the kitty probe sends one
         * after its dummy-image query): the terminal answers, writes nothing. */
        case 'c': break;
        default:
            errors_.push_back("unsupported CSI " + std::string(params) + final);
    }
}

void VtScreen::feed(std::string_view bytes) {
    /* A chunk that ended on an ESC left it undecided: it may introduce a
     * sequence or terminate the string the next chunk continues. */
    std::string held;
    if (pending_esc_) {
        held = '\x1b';
        held.append(bytes);
        bytes = held;
        pending_esc_ = false;
    }
    for (size_t pos = 0; pos < bytes.size();) {
        if (string_kind_ != 0) {
            const std::optional<StringEnd> end = string_end(bytes, pos, string_kind_);
            if (!end) {
                /* Still inside the string. A trailing ESC may be the first
                 * half of the ST the next chunk completes, so hold it out of
                 * the body rather than counting it in. */
                const bool trailing_esc = bytes.back() == '\x1b';
                pending_string_.append(bytes.substr(pos, bytes.size() - pos - (trailing_esc ? 1 : 0)));
                pending_esc_ = trailing_esc;
                return;  // still inside the string
            }
            pending_string_.append(bytes.substr(pos, end->body_len));
            if (string_kind_ == '_') record_apc(pending_string_);
            pending_string_.clear();
            string_kind_ = 0;
            pos = end->next;
            continue;
        }
        const Cluster c = next_cluster(bytes, pos);
        const std::string_view piece = bytes.substr(pos, c.len);
        pos += c.len;
        if (piece == "\x1b" && pos == bytes.size()) {
            pending_esc_ = true;  // introducer split across feeds
            break;
        }
        if (piece[0] == '\x1b') {
            if (piece.size() == 2 && (piece[1] == '_' || piece[1] == 'P')) {
                /* APC and DCS strings write nothing to the grid. */
                string_kind_ = piece[1];
                pending_string_.clear();
            } else if (piece.size() >= 3 && piece[1] == '[') {
                csi(piece.substr(2, piece.size() - 3), piece.back());
            } else if (piece.starts_with("\x1b]52;c;") && piece.back() == '\x07') {
                clipboard_ = std::string(piece.substr(7, piece.size() - 8));
            } else {
                errors_.push_back("unsupported escape");
            }
        } else if (piece == "\r") {
            cursor_.x = 0;
            pending_wrap_ = false;
        } else if (piece == "\n") {
            line_feed();
            pending_wrap_ = false;
        } else if (c.width == 0 && static_cast<unsigned char>(piece[0]) < 0x20) {
            errors_.push_back("unsupported control");
        } else {
            put(piece, std::max(1, c.width));
        }
    }
}

}  // namespace tui::test
