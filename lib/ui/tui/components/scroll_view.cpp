#include "scroll_view.hpp"

#include <algorithm>
#include <climits>

#include "../core/hooks.hpp"

namespace tui {

namespace {

struct ScrollArgs {
    ScrollViewProps p;
    std::vector<Element> children;
    bool operator==(const ScrollArgs&) const = default;
};

Element scroll_render(const ScrollArgs& a, Hooks& h) {
    const ScrollViewProps& p = a.p;
    const auto [offset, set_offset] = h.use_state(0);
    const auto [following, set_following] = h.use_state(p.follow_bottom);
    const FocusState focus = h.use_focus({.id = p.focus_id, .is_active = !p.focus_id.empty()});
    const std::function<int()> content_h = h.use_content_height();

    if (focus.focused && !p.scroll_top) {
        h.use_action("scroll", [p, offset = offset, following = following, set_offset = set_offset,
                                set_following = set_following, content_h](std::string_view act) {
            const int max = std::max(0, content_h() - p.height);
            const int cur = following ? max : std::min(offset, max);
            int next;
            if (act == "scroll.up") next = cur - 1;
            else if (act == "scroll.down") next = cur + 1;
            else if (act == "scroll.page_up") next = cur - p.height;
            else if (act == "scroll.page_down") next = cur + p.height;
            else if (act == "scroll.top") next = 0;
            else if (act == "scroll.bottom") next = max;
            else return false;
            next = std::clamp(next, 0, max);
            set_offset(next);
            set_following(p.follow_bottom && next == max);
            return true;
        });
    }

    /* The painter clamps the offset, so following the bottom needs no
     * measurement of children added this frame. */
    const int scroll = p.scroll_top ? *p.scroll_top : following ? INT_MAX : offset;
    return Box({.direction = FlexDirection::Column, .height = Dim::cells(p.height), .overflow = Overflow::Hidden,
                .scroll_y = scroll},
               {Box({.direction = FlexDirection::Column, .shrink = 0}, a.children)});
}

}  // namespace

Element ScrollView(ScrollViewProps p, std::vector<Element> children, Key key) {
    return create(scroll_render, ScrollArgs{std::move(p), std::move(children)}, std::move(key));
}

void register_scroll_bindings(Keymap& k) {
    k.bind("scroll", "up", "scroll.up");
    k.bind("scroll", "down", "scroll.down");
    k.bind("scroll", "pageup", "scroll.page_up");
    k.bind("scroll", "pagedown", "scroll.page_down");
    k.bind("scroll", "home", "scroll.top");
    k.bind("scroll", "end", "scroll.bottom");
}

}  // namespace tui
