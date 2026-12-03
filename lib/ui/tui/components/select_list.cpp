#include "select_list.hpp"

#include <algorithm>
#include <cctype>

#include "../core/hooks.hpp"

namespace tui {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const std::string& value_of(const SelectItem& it) { return it.value.empty() ? it.label : it.value; }

}  // namespace

SelectModel::SelectModel(std::vector<SelectItem> items, bool multi)
    : items_(std::move(items)), multi_(multi), checked_(items_.size(), false) {
    set_filter("");
}

void SelectModel::set_filter(std::string f) {
    filter_ = std::move(f);
    const std::string needle = lower(filter_);
    visible_.clear();
    for (size_t i = 0; i < items_.size(); i++) {
        if (lower(items_[i].label).find(needle) != std::string::npos) visible_.push_back(i);
    }
    highlighted_ = 0;
}

void SelectModel::set_items(std::vector<SelectItem> items) {
    std::vector<bool> checked(items.size(), false);
    for (size_t i = 0; i < items.size(); i++) {
        for (size_t j = 0; j < items_.size(); j++) {
            if (checked_[j] && value_of(items_[j]) == value_of(items[i])) checked[i] = true;
        }
    }
    items_ = std::move(items);
    checked_ = std::move(checked);
    set_filter(std::move(filter_));
}

void SelectModel::move(int delta) {
    if (visible_.empty()) return;
    const long next = static_cast<long>(highlighted_) + delta;
    highlighted_ = static_cast<size_t>(std::clamp<long>(next, 0, static_cast<long>(visible_.size()) - 1));
}

void SelectModel::home() { highlighted_ = 0; }

void SelectModel::end() { highlighted_ = visible_.empty() ? 0 : visible_.size() - 1; }

void SelectModel::toggle() {
    if (multi_ && !visible_.empty()) checked_[visible_[highlighted_]] = !checked_[visible_[highlighted_]];
}

std::vector<std::string> SelectModel::selected_values() const {
    std::vector<std::string> out;
    if (multi_) {
        for (size_t i = 0; i < items_.size(); i++) {
            if (checked_[i]) out.push_back(value_of(items_[i]));
        }
    } else if (!visible_.empty()) {
        out.push_back(value_of(items_[visible_[highlighted_]]));
    }
    return out;
}

namespace {

void pop_char(std::string& s) {
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
    if (!s.empty()) s.pop_back();
}

Element select_render(const SelectListProps& p, Hooks& h) {
    SelectModel& m = h.use_ref(SelectModel({}, false));
    bool& multi = h.use_ref(false);
    if (multi != p.multi) {
        m = SelectModel(p.items, p.multi);
        multi = p.multi;
    } else if (m.items() != p.items) {
        m.set_items(p.items);
    }
    bool& placed = h.use_ref(false);
    if (!placed && !m.items().empty()) {
        for (size_t i = 0; i < m.items().size(); i++) {
            if (!p.initial.empty() && m.items()[i].value == p.initial) m.move(static_cast<int>(i));
        }
        placed = true;
    }
    auto [version, set_version] = h.use_state_fn(0);
    auto bump = [set_version = set_version] { set_version([](const int& v) { return v + 1; }); };
    h.use_focus({.id = p.focus_id, .auto_focus = true});
    h.use_focus_scope(true);

    if (p.filter) {
        h.use_input([&m, bump, multi = p.multi](const InputEvent& ev) {
            const auto* k = std::get_if<KeyEvent>(&ev);
            if (!k || k->mods.ctrl || k->mods.alt) return false;
            std::string f = m.filter();
            if (k->code == KeyCode::Backspace) {
                pop_char(f);
            } else if (k->code == KeyCode::Char && !k->text.empty() && !(multi && k->text == " ")) {
                f += k->text;
            } else {
                return false;
            }
            m.set_filter(std::move(f));
            bump();
            return true;
        });
    }

    h.use_action("select", [&m, bump, p](std::string_view a) {
        const int page = std::max(1, p.max_visible);
        if (a == "select.up") m.move(-1);
        else if (a == "select.down") m.move(1);
        else if (a == "select.page_up") m.move(-page);
        else if (a == "select.page_down") m.move(page);
        else if (a == "select.home") m.home();
        else if (a == "select.end") m.end();
        else if (a == "select.toggle" && p.multi) m.toggle();
        else if (a == "select.choose") {
            if (!m.visible().empty()) p.on_select(m.selected_values());
            return true;
        } else if (a == "select.cancel") {
            p.on_cancel();
            return true;
        } else {
            return false;
        }
        bump();
        return true;
    });

    std::vector<Element> rows;
    const auto& vis = m.visible();
    if (vis.empty()) rows.push_back(Text({.dim = true}, "no matches"));
    const int n = static_cast<int>(vis.size()), shown = std::max(1, p.max_visible);
    const int hi = static_cast<int>(m.highlighted());
    const int start = std::clamp(hi - shown / 2, 0, std::max(0, n - shown));
    for (int i = start; i < std::min(n, start + shown); i++) {
        const SelectItem& it = m.items()[vis[static_cast<size_t>(i)]];
        std::vector<Element> spans = {i == hi ? Text({.color = "accent"}, "❯ ") : Text({}, "  ")};
        if (p.multi) spans.push_back(Text({}, m.checked(vis[static_cast<size_t>(i)]) ? "◉ " : "◯ "));
        spans.push_back(Text({}, it.label));
        if (!it.hint.empty()) spans.push_back(Text({.dim = true}, "  " + it.hint));
        rows.push_back(Text({}, std::move(spans)));
    }
    if (p.filter) rows.push_back(Text({.dim = true}, "/ " + m.filter()));
    return Box({.direction = FlexDirection::Column}, std::move(rows));
}

}  // namespace

Element SelectList(SelectListProps p, Key key) { return create(select_render, std::move(p), std::move(key)); }

void register_select_bindings(Keymap& k) {
    static const std::pair<const char*, const char*> kBindings[] = {
        {"up", "select.up"},           {"ctrl+p", "select.up"},     {"down", "select.down"},
        {"ctrl+n", "select.down"},     {"pageup", "select.page_up"}, {"pagedown", "select.page_down"},
        {"home", "select.home"},       {"end", "select.end"},        {"space", "select.toggle"},
        {"enter", "select.choose"},    {"escape", "select.cancel"},
    };
    for (const auto& [chord, action] : kBindings) k.bind("select", chord, action);
}

}  // namespace tui
