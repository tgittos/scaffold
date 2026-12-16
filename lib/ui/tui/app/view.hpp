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
    bool operator==(const AppProps&) const = default;
};

/* The interactive screen: committed transcript (Static), the streaming tail,
 * running tools, queued input, the status footer and (when interactive) the
 * prompt. */
Element App(const AppProps& p, Hooks& h);

/* Blank rows between consecutive transcript items. */
int gap(ItemKind prev, ItemKind next);

/* A whole transcript item as elements. */
Element render_item(const TranscriptItem& item);

/* Footer text: left is activity (busy, agents, or token counts), right is
 * context usage and the model name. */
std::string footer_left(const Status& s, bool busy);
std::string footer_right(const Status& s);

}  // namespace tui::app
