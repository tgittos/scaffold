#include "confirm.hpp"

#include "../core/hooks.hpp"

namespace tui {

namespace {

Element confirm_render(const ConfirmProps& p, Hooks& h) {
    h.use_focus({.id = "confirm", .auto_focus = true});
    h.use_focus_scope(true);
    h.use_input([p](const InputEvent& ev) {
        const auto* k = std::get_if<KeyEvent>(&ev);
        if (!k || k->mods.ctrl || k->mods.alt) return false;
        if (k->code == KeyCode::Enter) p.on_answer(p.default_yes);
        else if (k->code == KeyCode::Escape) p.on_answer(false);
        else if (k->code == KeyCode::Char && (k->ch == 'y' || k->ch == 'Y')) p.on_answer(true);
        else if (k->code == KeyCode::Char && (k->ch == 'n' || k->ch == 'N')) p.on_answer(false);
        else return false;
        return true;
    });
    return Text({}, p.message + (p.default_yes ? " (Y/n)" : " (y/N)"));
}

}  // namespace

Element Confirm(ConfirmProps p, Key key) { return create(confirm_render, std::move(p), std::move(key)); }

}  // namespace tui
