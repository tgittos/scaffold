#include "media_block.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "../core/hooks.hpp"
#include "../media/frame_host.hpp"

namespace tui {

namespace {

Element fallback_line(std::string text) {
    return Text({.color = "dim", .wrap = TextWrap::TruncateEnd}, std::move(text));
}

Element media_block_render(const MediaBlockProps& p, Hooks&) {
    const int cols = std::max(1, p.cols);
    const int rows = std::max(1, p.rows);
    std::vector<Element> lines;
    TextProps title_style{.color = p.focused ? "accent" : "text", .wrap = TextWrap::TruncateEnd};
    /* Focus shows on the border token and on the title row (accent, bold,
     * inverse) so a focused block reads as one while the transcript scrolls. */
    if (p.focused) {
        title_style.bold = true;
        title_style.inverse = true;
    }
    lines.push_back(Text(title_style, p.title));
    if (!p.graphics_supported || !p.has_frame) {
        lines.push_back(fallback_line("[media: " + p.title + "]"));
        lines.push_back(fallback_line(p.graphics_supported ? "loading…" : "graphics not supported in this terminal"));
    }
    /* The inner box clips the lines to the block's interior; the root box is
     * not Overflow::Hidden so the geometry clip stays the transcript's clip. */
    Element content = Box({.direction = FlexDirection::Column, .grow = 1, .overflow = Overflow::Hidden},
                          std::move(lines));
    return Box({.direction = FlexDirection::Column,
                .shrink = 0,
                .width = Dim::cells(cols),
                .height = Dim::cells(rows),
                .border = BorderStyle::Single,
                .border_token = p.focused ? "accent" : "dim",
                .media_tag = p.tag},
               {std::move(content)});
}

}  // namespace

Element MediaBlock(MediaBlockProps p, Key key) { return create(media_block_render, std::move(p), std::move(key)); }

const void* media_block_at(const MediaGeometrySet& geometry, Point at) {
    for (auto it = geometry.entries.rbegin(); it != geometry.entries.rend(); ++it) {
        if (!it->tag) continue;
        const Rect visible = it->abs_rect.intersect(it->clip);
        if (visible.contains(at)) return it->tag;
    }
    return nullptr;
}

}  // namespace tui
