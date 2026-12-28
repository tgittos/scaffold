#pragma once

#include <string>

#include <vector>

#include "../components/select_list.hpp"
#include "../core/hooks.hpp"
#include "state.hpp"

namespace tui::app {

struct AppProps {
    Store<AppState>* store = nullptr;
    Callback<void(std::string)> on_submit;
    Callback<void(const std::string&)> on_change;
    Callback<void()> on_eof;
    Callback<void(std::string)> on_choose;  // a Choice item was picked: its value
    Callback<void()> on_choose_cancel;
    std::vector<SelectItem> completions;  // slash commands listed under the prompt
    /* False for runs that never read the terminal (one-shot mode): no prompt,
     * no choice list, no cursor. */
    bool interactive = true;
    /* The transcript scrolls in a window that fills the screen above the
     * prompt instead of being committed to the terminal's scrollback. */
    bool fullscreen = false;
    bool operator==(const AppProps&) const = default;
};

/* The interactive screen: transcript (committed through Static, or scrolled
 * in a window when fullscreen), the streaming tail, running tools, queued
 * input, the status footer and (when interactive) the prompt. */
Element App(const AppProps& p, Hooks& h);

/* The `transcript` context: PgUp/PgDn page a fullscreen transcript and
 * Ctrl+End jumps back to its newest line. */
void register_transcript_bindings(Keymap& k);

/* Blank rows between consecutive transcript items. */
int gap(ItemKind prev, ItemKind next);

/* A whole transcript item as elements. */
Element render_item(const TranscriptItem& item);

/* Footer text: left is activity (busy or token counts), agents is the running
 * subagents and background tasks, right is context usage and the model name. */
std::string footer_left(const Status& s, bool busy);
std::string footer_agents(const Status& s);
std::string footer_right(const Status& s);

}  // namespace tui::app
