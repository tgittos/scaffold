#pragma once

#include <string>

#include "../core/element.hpp"

namespace tui {

struct ConfirmProps {
    std::string message;
    bool default_yes = true;
    Callback<void(bool)> on_answer;
    bool operator==(const ConfirmProps&) const = default;
};

/* "message (Y/n)": y/n answer, Enter takes the default, Escape answers no.
 * Opens a focus scope while mounted. */
Element Confirm(ConfirmProps p, Key key = {});

}  // namespace tui
