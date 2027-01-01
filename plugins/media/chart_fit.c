#define _GNU_SOURCE 1
#include "chart_fit.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cJSON.h>

/* Days since 1970-01-01 for a proleptic Gregorian date (days_from_civil). */
static long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097L + (long)doe - 719468L;
}

/* The first and last day a single ECharts calendar range string covers:
 * "YYYY" (a year), "YYYY-MM" (a month) or "YYYY-MM-DD" (a day). 0 on success. */
static int parse_day(const char *s, long *first, long *last) {
    int y = 0, m = 0, d = 0;
    char tail = '\0';
    if (s == NULL) return -1;
    const int n = sscanf(s, "%d-%d-%d%c", &y, &m, &d, &tail);
    /* A plausible Gregorian year only: y + 1 feeds days_from_civil, and an
     * extreme year such as INT_MAX would overflow it. */
    if (n < 1 || y < 1 || y > 9999) return -1;
    if (n == 1) {
        *first = days_from_civil(y, 1, 1);
        *last = days_from_civil(y + 1, 1, 1) - 1;
        return 0;
    }
    if (n == 2) {
        if (m < 1 || m > 12) return -1;
        *first = days_from_civil(y, m, 1);
        *last = days_from_civil(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) - 1;
        return 0;
    }
    if (n == 3 && tail == '\0') {
        if (m < 1 || m > 12 || d < 1 || d > 31) return -1;
        *first = days_from_civil(y, m, d);
        *last = *first;
        return 0;
    }
    return -1;
}

/* A calendar `range`: a range string or a [start, end] pair of them. */
static int range_days(const cJSON *range, long *first, long *last) {
    if (range == NULL) return -1;
    if (cJSON_IsString(range) && range->valuestring != NULL) return parse_day(range->valuestring, first, last);
    if (cJSON_IsArray(range) && cJSON_GetArraySize(range) == 2) {
        const cJSON *a = cJSON_GetArrayItem(range, 0);
        const cJSON *b = cJSON_GetArrayItem(range, 1);
        if (!cJSON_IsString(a) || !cJSON_IsString(b)) return -1;
        long af = 0, al = 0, bf = 0, bl = 0;
        if (parse_day(a->valuestring, &af, &al) != 0) return -1;
        if (parse_day(b->valuestring, &bf, &bl) != 0) return -1;
        *first = af;
        *last = bl;
        return 0;
    }
    return -1;
}

/* How many week columns ECharts lays a calendar out in: every week from the
 * one holding `first` to the one holding `last`, weeks starting on
 * `first_day` (0 = Sunday, as `dayLabel.firstDay`). */
static int calendar_weeks(long first, long last, int first_day) {
    const long days = last - first + 1;
    if (days <= 0) return 0;
    long wd = (first + 4) % 7; /* 1970-01-01 was a Thursday */
    if (wd < 0) wd += 7;
    long start = ((long)first_day % 7 + 7) % 7;
    long off = (wd - start) % 7;
    if (off < 0) off += 7;
    return (int)((off + days + 6) / 7);
}

static int num_of(const cJSON *obj, const char *key, double *out) {
    const cJSON *it = cJSON_GetObjectItem(obj, key);
    if (!cJSON_IsNumber(it)) return 0;
    *out = it->valuedouble;
    return 1;
}

/* The calendar's cell size in CSS px (a `cellSize` number or the width of a
 * [w, h] pair); 0 when the option leaves it to ECharts ("auto" or unset). */
static double cell_size_of(const cJSON *cal) {
    const cJSON *cs = cJSON_GetObjectItem(cal, "cellSize");
    if (cJSON_IsArray(cs)) cs = cJSON_GetArrayItem(cs, 0);
    return cJSON_IsNumber(cs) ? cs->valuedouble : 0;
}

typedef struct {
    char text[512];
    size_t len;
} Warning;

static void add_warning(Warning *w, const char *fmt, ...) {
    if (w->len + 2 >= sizeof(w->text)) return;
    if (w->len > 0) {
        w->text[w->len++] = ';';
        w->text[w->len++] = ' ';
        w->text[w->len] = '\0';
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(w->text + w->len, sizeof(w->text) - w->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        w->len += (size_t)n;
        if (w->len >= sizeof(w->text)) w->len = sizeof(w->text) - 1;
    }
}

/* A calendar with a numeric `cellSize` lays its weeks out in fixed-width
 * columns (`weeks x cellSize` CSS px) and is clipped past the viewport. */
static void check_calendar(const cJSON *cal, int css_w, Warning *w) {
    if (!cJSON_IsObject(cal)) return;
    const double cell = cell_size_of(cal);
    if (cell <= 0) return; /* "auto": ECharts sizes the cells to the box */
    long first = 0, last = 0;
    if (range_days(cJSON_GetObjectItem(cal, "range"), &first, &last) != 0) return;
    int first_day = 0;
    double fd = 0;
    const cJSON *dl = cJSON_GetObjectItem(cal, "dayLabel");
    if (cJSON_IsObject(dl) && num_of(dl, "firstDay", &fd)) first_day = (int)fd;
    const int weeks = calendar_weeks(first, last, first_day);
    if (weeks <= 0) return;
    double left = 0;
    if (!num_of(cal, "left", &left)) left = 0;
    const double need = left + (double)weeks * cell;
    if (need > (double)css_w + 0.5) {
        add_warning(w,
                    "the calendar needs about %.0f CSS px wide (%d weeks x cellSize %.0f%s) but the chart lays out at "
                    "%d CSS px wide: it will clip",
                    need, weeks, cell, left > 0 ? " plus left" : "", css_w);
    }
}

/* A grid whose numeric `left`+`right` (or `top`+`bottom`) already fill the
 * viewport leaves no room for the plot. */
static void check_grid(const cJSON *grid, int css_w, int css_h, Warning *w) {
    if (!cJSON_IsObject(grid)) return;
    double left = 0, right = 0, top = 0, bottom = 0;
    if (num_of(grid, "left", &left) && num_of(grid, "right", &right) && left + right > css_w + 0.5) {
        add_warning(w, "grid left+right = %.0f CSS px do not fit the %d CSS px wide chart: the plot is clipped", left + right,
                    css_w);
    }
    if (num_of(grid, "top", &top) && num_of(grid, "bottom", &bottom) && top + bottom > css_h + 0.5) {
        add_warning(w, "grid top+bottom = %.0f CSS px do not fit the %d CSS px tall chart: the plot is clipped", top + bottom,
                    css_h);
    }
}

char *chart_fit_warning(const char *spec_json, int css_w, int css_h) {
    if (spec_json == NULL || css_w <= 0 || css_h <= 0) return NULL;
    cJSON *root = cJSON_Parse(spec_json);
    if (root == NULL) return NULL;
    const cJSON *chart = root;
    if (cJSON_IsObject(root)) {
        const cJSON *wrapped = cJSON_GetObjectItem(root, "chart");
        if (wrapped != NULL) chart = wrapped;
    }
    Warning w;
    w.len = 0;
    w.text[0] = '\0';
    if (cJSON_IsObject(chart)) {
        check_calendar(cJSON_GetObjectItem(chart, "calendar"), css_w, &w);
        const cJSON *grid = cJSON_GetObjectItem(chart, "grid");
        if (cJSON_IsArray(grid)) {
            const cJSON *item = NULL;
            cJSON_ArrayForEach(item, grid) check_grid(item, css_w, css_h, &w);
        } else {
            check_grid(grid, css_w, css_h, &w);
        }
    }
    cJSON_Delete(root);
    if (w.len == 0) return NULL;
    char *out = strdup(w.text);
    return out;
}
