#include "basic.hpp"

#include <algorithm>
#include <cmath>

#include "../text/text.hpp"

namespace tui {

namespace {

Element spinner_render(const SpinnerProps& p, Hooks& h) {
    auto [tick, set_tick] = h.use_state_fn(0);
    h.use_interval(p.interval_ms, [set_tick] { set_tick([](const int& t) { return t + 1; }); });
    const size_t n = std::max<size_t>(1, p.frames.size());
    const std::string glyph = p.frames.empty() ? "" : p.frames[static_cast<size_t>(tick) % n];
    TextProps frame{.color = p.token};
    if (p.pulse && tick % 2 == 1) frame.dim = true;
    std::vector<Element> spans = {Text(frame, glyph)};
    if (!p.label.empty()) spans.push_back(Text({}, " " + p.label));
    return Text({}, std::move(spans));
}

/* Eighth-cell blocks from one eighth to seven eighths. */
constexpr const char* kPartials[] = {"▏", "▎", "▍", "▌", "▋", "▊", "▉"};

Element progress_render(const ProgressBarProps& p, Hooks& h) {
    /* An Auto bar fills its row less the label; before the first layout the
     * row is taken to be the terminal width. */
    const Rect rect = h.use_layout_rect();
    const int row = rect.w > 0 ? rect.w : h.use_terminal_size().w;
    const int label_w = p.label.empty() ? 0 : cell_width(p.label) + 1;
    const int cells = std::max(0, p.width.kind == Dim::Cells ? p.width.value : row - label_w);
    const double ratio = p.total > 0 ? std::clamp(p.value / p.total, 0.0, 1.0) : 0.0;
    std::string filled, empty;
    if (p.ascii) {
        const int full = static_cast<int>(std::floor(ratio * cells));
        filled.append(static_cast<size_t>(full), '#');
        empty.append(static_cast<size_t>(cells - full), '-');
    } else {
        const int eighths = static_cast<int>(std::floor(ratio * cells * 8));
        const int full = eighths / 8, partial = eighths % 8;
        for (int i = 0; i < full; i++) filled += "█";
        if (partial > 0) filled += kPartials[partial - 1];
        empty.append(static_cast<size_t>(cells - full - (partial > 0 ? 1 : 0)), ' ');
    }
    const BoxProps box{.width = Dim::cells(cells)};
    std::vector<Element> spans = {
        Box(box, {Text({.wrap = TextWrap::TruncateEnd},
                       {Text({.color = "accent"}, filled), Text({.color = "dim"}, empty)})})};
    if (!p.label.empty()) spans.push_back(Text({}, " " + p.label));
    return Box({.width = p.width.kind == Dim::Auto ? Dim::pct(100) : Dim{}}, std::move(spans));
}

}  // namespace

Element Spacer() { return Box({.grow = 1}); }

Element Newline(int count) { return Box({.height = Dim::cells(std::max(0, count))}); }

Element Spinner(SpinnerProps p, Key key) { return create(spinner_render, std::move(p), std::move(key)); }

Element ProgressBar(ProgressBarProps p, Key key) { return create(progress_render, std::move(p), std::move(key)); }

}  // namespace tui
