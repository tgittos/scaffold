#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "../core/element.hpp"
#include "../input/focus.hpp"
#include "../input/keymap.hpp"

namespace tui {

/* Written by a ScrollView on each render, so an owner that drives it
 * through scroll_top can page and clamp. */
struct ScrollMetrics {
    Rect view;                          // the window, on the last laid-out frame
    std::function<int()> content_height = [] { return 0; };
};

struct ScrollViewProps {
    int height = 10;  // <= 0: grows to fill the space its parent leaves
    std::optional<int> scroll_top;
    bool follow_bottom = false;
    FocusId focus_id;  // empty: not focusable, so keys never scroll it
    std::shared_ptr<ScrollMetrics> metrics;
    bool operator==(const ScrollViewProps&) const = default;
};

/* A fixed-height window onto its children. Handles the `scroll` keymap
 * context while focused. */
Element ScrollView(ScrollViewProps p, std::vector<Element> children, Key key = {});

void register_scroll_bindings(Keymap& k);

/* The offset a `scroll.*` action moves to from `cur`, clamped to [0, max];
 * nullopt for any other action. */
std::optional<int> scroll_target(std::string_view action, int cur, int max, int page);

}  // namespace tui
