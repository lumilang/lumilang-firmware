/* @req HW-40. xpt2046_fit.h: three taps fit a resistive panel's raw counts to its glass. */
#include <stdio.h>

#include "xpt2046_fit.h"

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { s_fail++; printf("FAIL  %s\n", what); } else { printf("ok    %s\n", what); } } while (0)

/* What a panel with calibration k reads at native (x, y): xpt_apply's inverse, plus noise. */
static void reading(const xpt_cal_t *k, int w, int h, int x, int y, int noise, int *rx, int *ry)
{
    int a = k->x0 + (k->x1 - k->x0) * x / (w - 1) + noise;
    int b = k->y0 + (k->y1 - k->y0) * y / (h - 1) - noise;
    *rx = k->swap ? b : a;
    *ry = k->swap ? a : b;
}

static void fits(const xpt_cal_t *truth, const char *what)
{
    const int w = 240, h = 320, nx[3] = {220, 21, 220}, ny[3] = {20, 20, 299};
    int rx[3], ry[3];
    for (int i = 0; i < 3; i++) {
        reading(truth, w, h, nx[i], ny[i], i == 1 ? 9 : -6, &rx[i], &ry[i]);
    }
    xpt_cal_t got;
    bool ok = xpt_fit(nx, ny, rx, ry, w, h, &got);
    uint16_t x, y;
    int ex, ey;
    reading(truth, w, h, 120, 160, 0, &ex, &ey);
    xpt_apply(&got, w, h, (uint16_t) ex, (uint16_t) ey, &x, &y);
    char line[160];
    snprintf(line, sizeof line, "%s: fitted, swap %d, the centre lands at %u,%u", what, got.swap, x, y);
    CHECK(ok && got.swap == truth->swap && x >= 116 && x <= 124 && y >= 156 && y <= 164, line);
}

int main(void)
{
    /* Elecrow's own figures, moved to the native frame (panel_xpt2046.c XPT_DEFAULT). */
    const xpt_cal_t elecrow = {369, 3862, 3820, 557, 0};
    fits(&elecrow, "the default's panel, mirrored on x and y");
    const xpt_cal_t swapped = {300, 3900, 250, 3700, 1};
    fits(&swapped, "a panel whose raw Y follows native x");

    int nx[3] = {220, 21, 220}, ny[3] = {20, 20, 299}, rx[3] = {2000, 2003, 1998}, ry[3] = {2010, 1995, 2004};
    xpt_cal_t got;
    CHECK(!xpt_fit(nx, ny, rx, ry, 240, 320, &got), "three taps in one spot are refused, not stored");

    uint16_t x, y;
    xpt_apply(&elecrow, 240, 320, 4095, 0, &x, &y);
    CHECK(x == 239 && y == 319, "a reading past the fitted edge clamps to the glass");
    xpt_cal_t bad = {100, 200, 100, 3000, 0};
    CHECK(!xpt_cal_ok(&bad), "a fit spanning under 400 counts is a slip");

    printf("%s\n", s_fail ? "xpt2046 fit: FAILED" : "xpt2046 fit: ok");
    return s_fail != 0;
}
