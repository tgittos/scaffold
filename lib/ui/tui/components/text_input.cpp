#include "text_input.hpp"

#include <algorithm>
#include <optional>
#include <vector>

#include "../core/hooks.hpp"
#include "../text/cluster.hpp"
#include "../text/text.hpp"
#include "../text/width.hpp"

namespace tui {

namespace {

std::string encode_utf8(char32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return out;
}

struct Wrapped {
    std::vector<std::string> rows;
    Point cursor;
};

/* Hard-wraps by cluster at `avail` cells; '\n' starts a row and a tab
 * becomes spaces to the next multiple of 8 columns. */
Wrapped wrap_value(const std::string& text, size_t cursor, int avail, const std::optional<char32_t>& mask) {
    const std::string mask_glyph = mask ? encode_utf8(*mask) : std::string();
    const int mask_w = mask ? std::max(0, codepoint_width(*mask)) : 0;
    Wrapped w{{""}, {}};
    int col = 0;
    for (size_t pos = 0; pos < text.size();) {
        const Cluster c = next_cluster(text, pos);
        if (text[pos] == '\n') {
            if (pos == cursor) w.cursor = {col, static_cast<int>(w.rows.size()) - 1};
            w.rows.emplace_back();
            col = 0;
            pos += c.len;
            continue;
        }
        const bool tab = text[pos] == '\t' && !mask;
        int cw = mask ? mask_w : tab ? 8 - col % 8 : c.width;
        if (col > 0 && col + cw > avail) {
            w.rows.emplace_back();
            col = 0;
            if (tab) cw = 8;
        }
        if (pos == cursor) w.cursor = {col, static_cast<int>(w.rows.size()) - 1};
        w.rows.back() += mask ? mask_glyph : tab ? std::string(static_cast<size_t>(cw), ' ') : text.substr(pos, c.len);
        col += cw;
        pos += c.len;
    }
    if (cursor >= text.size()) {
        if (col >= avail) {
            w.rows.emplace_back();
            col = 0;
        }
        w.cursor = {col, static_cast<int>(w.rows.size()) - 1};
    }
    return w;
}

/* The text after a leading '/', when the draft is a single slash token. */
std::optional<std::string> slash_token(const std::string& text) {
    if (text.empty() || text[0] != '/') return std::nullopt;
    if (text.find_first_of(" \t\n") != std::string::npos) return std::nullopt;
    return text.substr(1);
}

struct Completion {
    SelectModel model;
    std::optional<std::string> token;
    bool dismissed = false;

    void refilter() {
        model.set_filter(token.value_or(""));
        const auto& vis = model.visible();
        for (size_t i = 0; i < vis.size(); i++) {
            if (model.items()[vis[i]].label == model.filter()) {
                model.move(static_cast<int>(i));
                break;
            }
        }
    }
    void track(const std::string& text) {
        std::optional<std::string> t = slash_token(text);
        if (t == token) return;
        token = std::move(t);
        dismissed = false;
        refilter();
    }
};

Element text_input_render(const TextInputProps& p, Hooks& h) {
    LineEditor& ed = h.use_ref(LineEditor{});
    Completion& comp = h.use_ref(Completion{SelectModel(p.completions, false), std::nullopt, false});
    if (comp.model.items() != p.completions) {
        comp.model.set_items(p.completions);
        comp.refilter();
    }
    auto [version, set_version] = h.use_state_fn(0);
    ed.attach_history(p.use_history ? &History::instance() : nullptr);
    ed.skip_history(p.history_skip);
    const FocusState focus = h.use_focus({.id = p.focus_id});
    const Rect rect = h.use_layout_rect();
    const int width = rect.w > 0 ? rect.w : h.use_terminal_size().w;

    auto changed = [&ed, &comp, set_version, on_change = p.on_change](const std::string& before) {
        comp.track(ed.text());
        if (ed.text() != before) on_change(ed.text());
        set_version([](const int& v) { return v + 1; });
    };

    h.use_input(
        [&ed, changed](const InputEvent& ev) {
            std::string text;
            if (const auto* paste = std::get_if<PasteEvent>(&ev)) {
                /* Terminals send pasted line breaks as CR. */
                for (size_t i = 0; i < paste->text.size(); i++) {
                    if (paste->text[i] != '\r') text += paste->text[i];
                    else if (i + 1 >= paste->text.size() || paste->text[i + 1] != '\n') text += '\n';
                }
            } else if (const auto* k = std::get_if<KeyEvent>(&ev);
                       k && k->code == KeyCode::Char && !k->mods.ctrl && !k->mods.alt) {
                text = k->text;
            }
            if (text.empty()) return false;
            const std::string before = ed.text();
            ed.insert(text);
            changed(before);
            return true;
        },
        focus.focused);

    auto listing = [&ed, &comp, has = !p.completions.empty()] {
        return has && comp.token && ed.cursor() == ed.text().size() && !ed.searching() && !comp.dismissed &&
               !comp.model.visible().empty();
    };

    h.use_action("input", [&ed, &comp, changed, listing, set_version, p](std::string_view a) {
        const std::string before = ed.text();
        const bool history = a == "input.history_prev" || a == "input.history_next";
        if (listing()) {
            if (a == "input.complete") {
                const auto& m = comp.model;
                ed.set("/" + m.items()[m.visible()[m.highlighted()]].label);
                changed(before);
                comp.dismissed = true;
                return true;
            }
            if (a == "input.dismiss" || history) {
                if (history) comp.model.move(a == "input.history_prev" ? -1 : 1);
                else comp.dismissed = true;
                set_version([](const int& v) { return v + 1; });
                return true;
            }
        }
        if (a == "input.complete" || a == "input.dismiss") return false;
        if (a == "input.delete_or_eof" && before.empty() && !ed.searching()) {
            p.on_eof();
            return true;
        }
        if (a == "input.newline" && !p.multiline) return false;
        if (!ed.apply(a)) {
            if (a != "input.submit") return false;
            std::string value = ed.text();
            if (p.use_history && !value.empty()) History::instance().add(value);
            ed.set("");
            changed(before);
            p.on_submit(std::move(value));
            return true;
        }
        changed(before);
        if (history) comp.dismissed = true;
        return true;
    });

    const std::string prompt =
        ed.searching() ? "(reverse-i-search)`" + ed.search_query() + "': " : p.prompt;
    const int pw = cell_width(prompt);
    const Wrapped w = wrap_value(ed.text(), ed.cursor(), std::max(1, width - pw), p.mask);

    std::vector<Element> rows;
    rows.reserve(w.rows.size());
    Element first = ed.text().empty() && !ed.searching() && !p.placeholder.empty()
                        ? Text({.dim = true}, p.placeholder)
                        : Text({}, w.rows[0]);
    rows.push_back(Text({}, {Text({.color = "prompt"}, prompt), std::move(first)}));
    const std::string indent(static_cast<size_t>(pw), ' ');
    for (size_t i = 1; i < w.rows.size(); i++) rows.push_back(Text({}, indent + w.rows[i]));

    if (listing()) {
        const auto& m = comp.model;
        const int avail = std::max(1, width - 2);
        /* At most half the terminal, so the prompt row stays on screen. */
        const int n = static_cast<int>(m.visible().size());
        const int shown = std::max(1, h.use_terminal_size().h / 2);
        const int hi = static_cast<int>(m.highlighted());
        const int start = std::clamp(hi - shown / 2, 0, std::max(0, n - shown));
        for (int row = start; row < std::min(n, start + shown); row++) {
            const size_t i = static_cast<size_t>(row);
            const SelectItem& it = m.items()[m.visible()[i]];
            const std::string label = truncate("/" + it.label, avail);
            const int rest = avail - cell_width(label);
            std::vector<Element> spans = {i == m.highlighted() ? Text({.color = "accent"}, "❯ ") : Text({}, "  "),
                                          Text({}, label)};
            if (!it.hint.empty() && rest > 2) spans.push_back(Text({.dim = true}, truncate("  " + it.hint, rest)));
            rows.push_back(Text({}, std::move(spans)));
        }
    }

    if (focus.focused) h.use_cursor(Point{pw + w.cursor.x, w.cursor.y});
    else h.use_cursor(std::nullopt);
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100)}, std::move(rows));
}

}  // namespace

Element TextInput(TextInputProps p, Key key) { return create(text_input_render, std::move(p), std::move(key)); }

}  // namespace tui
