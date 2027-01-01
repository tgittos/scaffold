#pragma once

#include <string>

#include "../core/element.hpp"
#include "../geometry.hpp"

namespace tui {

struct MediaGeometrySet;

/* One media view's transcript block. It is a fixed cols x rows box whose
 * border and title carry the focus visuals, and whose root Box carries the
 * view's geometry tag so the painter records the block's rect this frame. The
 * fallback text shows while graphics are unavailable or no frame arrived. */
struct MediaBlockProps {
    std::string title;
    int cols = 1;
    int rows = 1;
    bool focused = false;
    bool graphics_supported = true;  // false → "graphics not supported in this terminal"
    bool has_frame = false;          // false while pending → "loading…"
    const void* tag = nullptr;       // FrameHost::view_tag(view)
    bool operator==(const MediaBlockProps&) const = default;
};

Element MediaBlock(MediaBlockProps p, Key key = {});

/* The view tag whose visible rect (abs_rect ∩ clip) contains `at`, from the
 * geometry the painter collected for this frame; nullptr when none. The hit
 * rect is this visible rect, never a stale layout snapshot. */
const void* media_block_at(const MediaGeometrySet& geometry, Point at);

}  // namespace tui
