/* @req HW-40. A resistive touch panel's raw ADC counts, fitted to the glass.
 *
 * Pure arithmetic, so the host can test it (panel/test/test_xpt2046_fit.c).
 * The fit maps raw counts into the panel's native frame - the frame a
 * capacitive controller reports in - and esp_lcd_touch then applies the
 * panel's own mirror and swap, so a live rotation needs no new fit. */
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

/* Least squares r = p*n + q over three taps; returns |corr(n, r)| (0..1) and the counts at n = 0 and n = len-1. */
static inline double xpt_line(const int n[3], const int r[3], int len, int *at0, int *at1)
{
    double mn = (n[0] + n[1] + n[2]) / 3.0, mr = (r[0] + r[1] + r[2]) / 3.0, snn = 0, srr = 0, snr = 0;
    for (int i = 0; i < 3; i++) {
        snn += (n[i] - mn) * (n[i] - mn);
        srr += (r[i] - mr) * (r[i] - mr);
        snr += (n[i] - mn) * (r[i] - mr);
    }
    if (snn <= 0 || srr <= 0) {
        return 0;
    }
    double p = snr / snn, q = mr - p * mn;
    *at0 = (int) (q + (q < 0 ? -0.5 : 0.5));
    double e = p * (len - 1) + q;
    *at1 = (int) (e + (e < 0 ? -0.5 : 0.5));
    double c = snr / __builtin_sqrt(snn * srr);
    return c < 0 ? -c : c;
}

/* Three taps at native points (nx, ny) read raw (rx, ry): which raw axis follows which native
 * one, and where each reads at the glass's edges. False when no assignment correlates well. */
static inline bool xpt_fit(const int nx[3], const int ny[3], const int rx[3], const int ry[3], int w, int h,
                           xpt_cal_t *out)
{
    xpt_cal_t s = {0}, t = {0};
    double ss = xpt_line(nx, rx, w, &s.x0, &s.x1) + xpt_line(ny, ry, h, &s.y0, &s.y1);
    double ts = xpt_line(nx, ry, w, &t.x0, &t.x1) + xpt_line(ny, rx, h, &t.y0, &t.y1);
    t.swap = 1;
    *out = ts > ss ? t : s;
    return (ts > ss ? ts : ss) >= 1.8 && xpt_cal_ok(out);
}
