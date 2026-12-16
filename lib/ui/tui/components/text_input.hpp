#pragma once

#include <optional>
#include <string>
#include <vector>

#include "../core/element.hpp"
#include "../input/focus.hpp"
#include "line_editor.hpp"
#include "select_list.hpp"

namespace tui {

struct TextInputProps {
    std::string prompt = "> ";
    std::string placeholder;
    bool multiline = true;
    std::optional<char32_t> mask;
    FocusId focus_id = "input";
    bool use_history = true;
    std::vector<std::string> history_skip;  // entries Up/Down step over
    /* Listed below the prompt while the draft is `/` plus a filter token;
     * Tab completes the highlighted label and Escape hides the list. */
    std::vector<SelectItem> completions;
    Callback<void(std::string)> on_submit;
    Callback<void(const std::string&)> on_change;
    Callback<void()> on_eof;
    bool operator==(const TextInputProps&) const = default;
};

/* A prompt plus an editable value that hard-wraps at the available width.
 * Handles the `input` keymap context (register_text_input_bindings). */
Element TextInput(TextInputProps p, Key key = {});

}  // namespace tui
