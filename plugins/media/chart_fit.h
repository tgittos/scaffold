/*
 * chart_fit — warnings about fixed pixel geometry in an ECharts option that
 * cannot fit the CSS viewport the chart lays out at.
 *
 * An ECharts option is laid out in CSS pixels at the view's CSS viewport: its
 * cell box in device pixels divided by tg's scale ratio (2 on a retina cell,
 * 1 on a low-density one). Parts with fixed geometry - a calendar's weeks x
 * cellSize, a grid's left+right or top+bottom - do not shrink to fit the
 * viewport and are clipped when they are larger. `chart_fit_warning()` reads
 * the option and names anything that cannot fit; it is only a hint in the
 * snapshot reply, never a refusal, and it says nothing when the option has no
 * fixed geometry it can compute (percentages, `cellSize: "auto"`, no range).
 */
#ifndef CHART_FIT_H
#define CHART_FIT_H

#include <stddef.h>

/* One line naming the first fixed geometry that cannot fit a `css_w` x
 * `css_h` CSS viewport, written to `out` (malloc'd, NULL when nothing is
 * wrong or the option cannot be measured). `spec_json` is the view's tg open
 * spec text (`{"chart": <option>}`); a bare option object is accepted too. */
char *chart_fit_warning(const char *spec_json, int css_w, int css_h);

#endif
