#pragma once

#include <algorithm>

namespace tui {

struct Size {
    int w = 0, h = 0;
    bool operator==(const Size&) const = default;
};

struct Point {
    int x = 0, y = 0;
    bool operator==(const Point&) const = default;
};

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool operator==(const Rect&) const = default;

    Rect intersect(const Rect& o) const {
        const int x0 = std::max(x, o.x), y0 = std::max(y, o.y);
        const int x1 = std::min(x + w, o.x + o.w), y1 = std::min(y + h, o.y + o.h);
        return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }

    bool contains(Point p) const { return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h; }
};

}  // namespace tui
