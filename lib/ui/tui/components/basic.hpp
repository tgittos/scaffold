#pragma once

#include <string>
#include <vector>

#include "../core/hooks.hpp"

namespace tui {

Element Spacer();                 // takes the free space on its parent's main axis
Element Newline(int count = 1);   // count blank rows

struct SpinnerProps {
    std::vector<std::string> frames = {"●"};
    bool pulse = true;  // odd ticks are dim
    int interval_ms = 300;
    std::string token = "spinner";
    std::string label;
    bool operator==(const SpinnerProps&) const = default;
};
Element Spinner(SpinnerProps p, Key key = {});

struct ProgressBarProps {
    double value = 0;
    double total = 1;
    Dim width;  // Auto = grow to fill the row
    bool ascii = false;
    std::string label;
    bool operator==(const ProgressBarProps&) const = default;
};
Element ProgressBar(ProgressBarProps p, Key key = {});

}  // namespace tui
