#pragma once

#include <concepts>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "../layout/layout.hpp"

namespace tui {

using Key = std::string;  // empty = matched by position

enum class BorderStyle { None, Single, Double, Round, Bold, Ascii };
enum class TextWrap { Wrap, Hard, TruncateEnd, TruncateMiddle, TruncateStart };

/* Box props. Declaration order is the designated-initialiser order. */
struct BoxProps {
    FlexDirection direction = FlexDirection::Row;
    FlexWrap wrap = FlexWrap::NoWrap;
    Justify justify = Justify::Start;
    Align align_items = Align::Stretch;
    Align align_self = Align::Auto;
    int grow = 0;
    int shrink = 1;
    Dim basis;
    Dim width, height, min_width, min_height, max_width, max_height;
    std::optional<int> padding, padding_x, padding_y, padding_top, padding_right, padding_bottom, padding_left;
    std::optional<int> margin, margin_x, margin_y, margin_top, margin_right, margin_bottom, margin_left;
    int gap = 0;
    std::optional<int> row_gap, column_gap;
    BorderStyle border = BorderStyle::None;
    std::string border_token = "dim";
    bool border_top = true, border_right = true, border_bottom = true, border_left = true;
    std::string background;  // theme token; empty = none
    Position position = Position::Relative;
    std::optional<int> top, right, bottom, left;
    Overflow overflow = Overflow::Visible;
    int scroll_y = 0;  // paint offset of children; layout unaffected
    bool display_none = false;
    /* Opaque geometry tag (MediaBlock sets its media view tag); the painter
     * records this box's absolute rect and clip into the frame's
     * MediaGeometrySet. */
    const void *media_tag = nullptr;
    bool operator==(const BoxProps&) const = default;
};

/* Side beats axis beats all; each enabled border side is one cell. */
LayoutStyle to_layout(const BoxProps& p);

struct TextProps {
    std::string color = "text";  // theme token
    std::optional<bool> bold, dim, italic, underline, inverse, strikethrough;
    TextWrap wrap = TextWrap::Wrap;
    bool operator==(const TextProps&) const = default;
};

/* A std::function prop. Two set Callbacks never compare equal, so a parent
 * passing one re-renders the child and the child always sees the newest. */
template <class Sig>
class Callback;

template <class R, class... A>
class Callback<R(A...)> {
public:
    Callback() = default;
    template <class F>
        requires std::is_invocable_r_v<R, F&, A...>
    Callback(F f) : fn_(std::move(f)) {}
    explicit operator bool() const { return static_cast<bool>(fn_); }
    R operator()(A... a) const {
        if constexpr (std::is_void_v<R>) {
            if (fn_) fn_(a...);
        } else {
            return fn_ ? fn_(a...) : R{};
        }
    }
    bool operator==(const Callback& o) const { return !fn_ && !o.fn_; }

private:
    std::function<R(A...)> fn_;
};

class Hooks;
struct Node;
using Element = std::shared_ptr<const Node>;

enum class NodeKind { Box, Text, Fragment, Static, Component };

using AnyFn = void (*)();

struct ComponentDesc {
    AnyFn fn;  // identity of the component type
    std::shared_ptr<const void> props;
    bool (*equal)(const void* a, const void* b);
    Element (*render)(AnyFn fn, const void* props, Hooks& h);
};

struct StaticDesc {
    size_t count = 0;
    std::function<Element(size_t index)> render_item;
};

struct Node {
    NodeKind kind = NodeKind::Fragment;
    Key key;
    std::variant<std::monostate, BoxProps, TextProps, StaticDesc, ComponentDesc> props;
    std::vector<Element> children;
    std::string text;
};

Element Box(BoxProps p, std::vector<Element> children = {}, Key key = {});
Element Text(TextProps p, std::string content, Key key = {});
Element Text(TextProps p, std::vector<Element> spans, Key key = {});  // nested Text only
Element Fragment(std::vector<Element> children, Key key = {});

/* Each item is rendered once, when it first appears, and committed above the
 * live region; items already committed are never rendered again. */
Element Static(size_t count, std::function<Element(size_t index)> render_item, Key key = {});

template <class P>
    requires std::equality_comparable<P>
Element create(Element (*fn)(const P&, Hooks&), P props, Key key = {}) {
    auto node = std::make_shared<Node>();
    node->kind = NodeKind::Component;
    node->key = std::move(key);
    node->props = ComponentDesc{
        reinterpret_cast<AnyFn>(fn),
        std::make_shared<const P>(std::move(props)),
        [](const void* a, const void* b) { return *static_cast<const P*>(a) == *static_cast<const P*>(b); },
        [](AnyFn f, const void* p, Hooks& h) {
            return reinterpret_cast<Element (*)(const P&, Hooks&)>(f)(*static_cast<const P*>(p), h);
        },
    };
    return node;
}

}  // namespace tui
