/* @req HW-40. A resistive touch panel's raw ADC counts, fitted to the glass.
 *
 * Pure arithmetic, so the host can test it (panel/test/test_xpt2046_fit.c).
 * The fit maps raw counts into the panel's native frame - the frame a
 * capacitive controller reports in - and esp_lcd_touch then applies the
 * panel's own mirror and swap, so a live rotation needs no new fit. The
 * setup line carries it as tcal=x0,x1,y0,y1,swap. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* Raw count at native x = 0 and x = w-1, at y = 0 and y = h-1; swap: raw Y moves native x. */
typedef struct {
    int x0, x1, y0, y1, swap;
} xpt_cal_t;

/* A fit spanning less than this many counts across the glass is a slip, not a panel. */
#define XPT_MIN_SPAN 400
#define XPT2046_TAPS_MAX 4

static inline bool xpt_cal_ok(const xpt_cal_t *k)
{
    return abs(k->x1 - k->x0) >= XPT_MIN_SPAN && abs(k->y1 - k->y0) >= XPT_MIN_SPAN
           && (k->swap == 0 || k->swap == 1);
}

static inline uint16_t xpt_axis(int raw, int r0, int r1, int n)
{
    int v = (raw - r0) * (n - 1) / (r1 - r0);
    return (uint16_t) (v < 0 ? 0 : v > n - 1 ? n - 1 : v);
}

/* Raw (rx, ry) to native (x, y) on a w x h native frame. */
static inline void xpt_apply(const xpt_cal_t *k, int w, int h, uint16_t rx, uint16_t ry, uint16_t *x, uint16_t *y)
{
    *x = xpt_axis(k->swap ? ry : rx, k->x0, k->x1, w);
    *y = xpt_axis(k->swap ? rx : ry, k->y0, k->y1, h);
}

/* Least squares raw = slope * native + offset over `count` taps; returns |corr(native, raw)| (0..1) and the counts at
 * native 0 and length-1. */
static inline double xpt2046_axis_line(const int *native, const int *raw, int count, int length, int *at_start, int *at_end)
{
    double mean_native = 0, mean_raw = 0, native_spread = 0, raw_spread = 0, together = 0;
    for (int tap = 0; tap < count; tap++) {
        mean_native += native[tap] / (double) count;
        mean_raw += raw[tap] / (double) count;
    }
    for (int tap = 0; tap < count; tap++) {
        native_spread += (native[tap] - mean_native) * (native[tap] - mean_native);
        raw_spread += (raw[tap] - mean_raw) * (raw[tap] - mean_raw);
        together += (native[tap] - mean_native) * (raw[tap] - mean_raw);
    }
    if (native_spread <= 0 || raw_spread <= 0) {
        return 0;
    }
    double slope = together / native_spread, offset = mean_raw - slope * mean_native, end = slope * (length - 1) + offset;
    *at_start = (int) (offset + (offset < 0 ? -0.5 : 0.5));
    *at_end = (int) (end + (end < 0 ? -0.5 : 0.5));
    double correlation = together / __builtin_sqrt(native_spread * raw_spread);
    return correlation < 0 ? -correlation : correlation;
}

/* `count` taps at native points read raw counts: which raw axis follows which native one, and where each reads at the
 * glass's edges. False when no assignment correlates well. */
static inline bool xpt2046_fit_taps(const int *native_x, const int *native_y, const int *raw_x, const int *raw_y, int count,
                                    int width, int height, xpt_cal_t *out)
{
    xpt_cal_t straight = {0}, crossed = {0};
    double straight_score = xpt2046_axis_line(native_x, raw_x, count, width, &straight.x0, &straight.x1)
                            + xpt2046_axis_line(native_y, raw_y, count, height, &straight.y0, &straight.y1);
    double crossed_score = xpt2046_axis_line(native_x, raw_y, count, width, &crossed.x0, &crossed.x1)
                           + xpt2046_axis_line(native_y, raw_x, count, height, &crossed.y0, &crossed.y1);
    crossed.swap = 1;
    *out = crossed_score > straight_score ? crossed : straight;
    return (crossed_score > straight_score ? crossed_score : straight_score) >= 1.8 && xpt_cal_ok(out);
}

/* Taps at points shown on the glass: esp_lcd_touch's mirror then swap of a native width x height frame, undone, then
 * fitted. */
static inline bool xpt2046_fit_shown(const int *shown_x, const int *shown_y, const int *raw_x, const int *raw_y, int count,
                                     bool swap_xy, bool mirror_x, bool mirror_y, int width, int height, xpt_cal_t *out)
{
    int native_x[XPT2046_TAPS_MAX], native_y[XPT2046_TAPS_MAX];
    for (int tap = 0; tap < count && tap < XPT2046_TAPS_MAX; tap++) {
        int across = swap_xy ? shown_y[tap] : shown_x[tap], down = swap_xy ? shown_x[tap] : shown_y[tap];
        native_x[tap] = mirror_x ? width - across : across;
        native_y[tap] = mirror_y ? height - down : down;
    }
    return count <= XPT2046_TAPS_MAX && xpt2046_fit_taps(native_x, native_y, raw_x, raw_y, count, width, height, out);
}
