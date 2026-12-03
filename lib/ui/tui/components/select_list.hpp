#pragma once

#include <string>
#include <vector>

#include "../core/element.hpp"
#include "../input/focus.hpp"
#include "../input/keymap.hpp"

namespace tui {

struct SelectItem {
    std::string label;
    std::string value;
    std::string hint;
    bool operator==(const SelectItem&) const = default;
};

/* Selection state over a filtered item list. */
class SelectModel {
public:
    SelectModel(std::vector<SelectItem> items, bool multi);

    void set_filter(std::string f);  // case-insensitive substring of the label
    /* Replaces the items, keeping the filter and the checks of items whose
     * value is unchanged. */
    void set_items(std::vector<SelectItem> items);
    const std::string& filter() const { return filter_; }
    const std::vector<size_t>& visible() const { return visible_; }  // indices into items()
    const std::vector<SelectItem>& items() const { return items_; }

    void move(int delta);
    void home();
    void end();
    void toggle();
    size_t highlighted() const { return highlighted_; }  // index into visible()
    bool checked(size_t item) const { return checked_[item]; }
    std::vector<std::string> selected_values() const;  // multi: checked, in item order; else the highlighted one

private:
    std::vector<SelectItem> items_;
    bool multi_;
    std::string filter_;
    std::vector<size_t> visible_;
    std::vector<bool> checked_;
    size_t highlighted_ = 0;
};

struct SelectListProps {
    std::vector<SelectItem> items;
    bool multi = false;
    bool filter = false;
    int max_visible = 10;
    std::string initial;  // value of the item highlighted when the list opens
    FocusId focus_id = "select";
    Callback<void(std::vector<std::string>)> on_select;
    Callback<void()> on_cancel;
    bool operator==(const SelectListProps&) const = default;
};

/* Opens a focus scope while mounted; handles the `select` keymap context. */
Element SelectList(SelectListProps p, Key key = {});

void register_select_bindings(Keymap& k);

}  // namespace tui
