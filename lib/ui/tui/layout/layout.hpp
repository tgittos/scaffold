#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "../geometry.hpp"

namespace tui {

struct Dim {
    enum Kind : uint8_t { Auto, Cells, Percent } kind = Auto;
    int value = 0;
    static Dim cells(int n) { return {Cells, n}; }
    static Dim pct(int p) { return {Percent, p}; }
    bool operator==(const Dim&) const = default;
};

struct Edges {
    int top = 0, right = 0, bottom = 0, left = 0;
    bool operator==(const Edges&) const = default;
};

enum class FlexDirection { Row, Column, RowReverse, ColumnReverse };
enum class FlexWrap { NoWrap, Wrap, WrapReverse };
enum class Justify { Start, Center, End, SpaceBetween, SpaceAround, SpaceEvenly };
enum class Align { Auto, Start, Center, End, Stretch };
enum class Position { Relative, Absolute };
enum class Overflow { Visible, Hidden };

/* The CSS flexbox subset that has meaning on a cell grid. Defaults follow
 * Ink: row direction, shrink 1, stretch on the cross axis. */
struct LayoutStyle {
    FlexDirection direction = FlexDirection::Row;
    FlexWrap wrap = FlexWrap::NoWrap;
    Justify justify = Justify::Start;
    Align align_items = Align::Stretch;
    Align align_self = Align::Auto;
    Align align_content = Align::Start;
    int grow = 0;
    int shrink = 1;
    Dim basis;
    Dim width, height, min_width, min_height, max_width, max_height;
    Edges padding, margin, border;
    int row_gap = 0, column_gap = 0;
    Position position = Position::Relative;
    std::optional<int> top, right, bottom, left;
    Overflow overflow = Overflow::Visible;
    bool display_none = false;
    bool operator==(const LayoutStyle&) const = default;
};

/* Size of a leaf's content when given at most available_width cells; the
 * width may be 0 (a squeezed column), and is very large when unbounded. */
using MeasureFn = std::function<Size(int available_width)>;

struct LayoutNode {
    /* Memoised natural_size() results: a node is asked with one or two
     * argument sets per pass and the answers hold until its generation
     * changes. */
    struct SizeMemo {
        uint64_t gen = 0;
        int aw = 0, pw = 0, ph = 0, fw = 0;
        Size size;
    };
    LayoutStyle style;
    std::vector<LayoutNode*> children;
    MeasureFn measure;
    Rect rect;  // border box, root coordinates
    bool dirty = true;
    /* Generation of this subtree: bumped (on ancestors too) whenever a
     * node's style, measure or children change. Cached natural sizes, laid
     * out rects and paint bounds stay valid while it is unchanged. */
    uint64_t gen = 0;
    SizeMemo memo[2];
    int memo_next = 0;
    /* The last layout: a node whose generation and box match reuses its
     * children's rects instead of laying them out again. */
    uint64_t laid_gen = 0;
    bool laid_definite = false;
    /* Painted extent relative to the node's rect origin (text can overflow
     * a squeezed rect downward), cached per generation. An absolutely
     * positioned child makes the extent unbounded: `escapes`. */
    int paint_dx = 0, paint_dy = 0, paint_w = 0, paint_h = 0;
    uint64_t paint_gen = 0;
    bool escapes = false;
};

/* Lays out the tree. The root is available_width wide unless its width is
 * set; its height is its content height unless available_height is given. */
void compute_layout(LayoutNode& root, int available_width, std::optional<int> available_height);

/* A fresh generation for a node whose subtree changed. */
uint64_t next_layout_gen();

/* Where the node and its descendants may paint, relative to its rect
 * origin; computed on demand and cached until the generation changes. */
void layout_paint_bounds(LayoutNode& n);

void mark_dirty(LayoutNode& n);

/* Rows n's children occupy below its content top on the last layout,
 * padding included. */
int content_height(const LayoutNode& n);

}  // namespace tui
