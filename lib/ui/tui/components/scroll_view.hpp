#pragma once

#include <optional>
#include <vector>

#include "../core/element.hpp"
#include "../input/focus.hpp"
#include "../input/keymap.hpp"

namespace tui {

struct ScrollViewProps {
    int height = 10;
    std::optional<int> scroll_top;
    bool follow_bottom = false;
    FocusId focus_id;  // empty: not focusable, so keys never scroll it
    bool operator==(const ScrollViewProps&) const = default;
};

/* A fixed-height window onto its children. Handles the `scroll` keymap
 * context while focused. */
Element ScrollView(ScrollViewProps p, std::vector<Element> children, Key key = {});

void register_scroll_bindings(Keymap& k);

}  // namespace tui
