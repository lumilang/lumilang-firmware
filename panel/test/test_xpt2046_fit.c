/* @req HW-40. xpt2046_fit.h: four corner taps fit a resistive panel's raw counts to its glass, whichever way it is
 * mirrored, swapped or turned.
 *
 *     cc -Wall -Wextra -Werror -o test_xpt2046_fit test_xpt2046_fit.c -I../../components/board_io/include -lm && ./test_xpt2046_fit
 */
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

/* A glass frame: esp_lcd_touch mirrors a native point against the maxima, then swaps it. */
typedef struct {
    bool swap_xy, mirror_x, mirror_y;
    int width, height;   /* native */
} frame_t;

static void shown_from_native(const frame_t *frame, int x, int y, int *shown_x, int *shown_y)
{
    x = frame->mirror_x ? frame->width - x : x;
    y = frame->mirror_y ? frame->height - y : y;
    *shown_x = frame->swap_xy ? y : x;
    *shown_y = frame->swap_xy ? x : y;
}

static void native_from_shown(const frame_t *frame, int shown_x, int shown_y, int *x, int *y)
{
    *x = frame->swap_xy ? shown_y : shown_x;
    *y = frame->swap_xy ? shown_x : shown_y;
    *x = frame->mirror_x ? frame->width - *x : *x;
    *y = frame->mirror_y ? frame->height - *y : *y;
}

/* Four presses at the targets the glass shows, for each of the eight ways a frame can be mirrored and swapped: the
 * fit read back through esp_lcd_touch lands every press, and the centre (the fifth point), within 4 px of where it
 * was shown. */
static void fits_every_frame(const xpt_cal_t *truth, const char *what)
{
    const int noise[5] = {9, -6, 4, -11, 0};
    for (int flags = 0; flags < 8; flags++) {
        frame_t frame = {.swap_xy = flags & 4, .mirror_x = flags & 1, .mirror_y = flags & 2, .width = 240, .height = 320};
        int shown_width = frame.swap_xy ? frame.height : frame.width, shown_height = frame.swap_xy ? frame.width : frame.height;
        const int shown_x[5] = {24, shown_width - 24, shown_width - 24, 24, shown_width / 2};
        const int shown_y[5] = {24, 24, shown_height - 24, shown_height - 24, shown_height / 2};
        int raw_x[5], raw_y[5], worst = 0;
        for (int point = 0; point < 5; point++) {
            int x, y;
            native_from_shown(&frame, shown_x[point], shown_y[point], &x, &y);
            reading(truth, frame.width, frame.height, x, y, noise[point], &raw_x[point], &raw_y[point]);
        }
        xpt_cal_t got;
        bool ok = xpt2046_fit_shown(shown_x, shown_y, raw_x, raw_y, 4, frame.swap_xy, frame.mirror_x, frame.mirror_y,
                                    frame.width, frame.height, &got);
        for (int point = 0; ok && point < 5; point++) {
            uint16_t fitted_x, fitted_y;
            int landed_x, landed_y;
            xpt_apply(&got, frame.width, frame.height, (uint16_t) raw_x[point], (uint16_t) raw_y[point], &fitted_x, &fitted_y);
            shown_from_native(&frame, fitted_x, fitted_y, &landed_x, &landed_y);
            int off_x = abs(landed_x - shown_x[point]), off_y = abs(landed_y - shown_y[point]);
            worst = off_x > worst ? off_x : off_y > worst ? off_y : worst;
        }
        char line[200];
        snprintf(line, sizeof line, "%s, frame swap %d mirror %d,%d: fitted (swap %d), worst %d px", what, frame.swap_xy,
                 frame.mirror_x, frame.mirror_y, got.swap, worst);
        CHECK(ok && got.swap == truth->swap && worst <= 4, line);
    }
}

int main(void)
{
    /* Elecrow's own figures, moved to the native frame (panel_xpt2046.c XPT_DEFAULT). */
    const xpt_cal_t elecrow = {369, 3862, 3820, 557, 0};
    fits_every_frame(&elecrow, "the default's panel, mirrored on x and y");
    const xpt_cal_t swapped = {300, 3900, 250, 3700, 1};
    fits_every_frame(&swapped, "a panel whose raw Y follows native x");

    int native_x[4] = {24, 216, 216, 24}, native_y[4] = {24, 24, 296, 296};
    int still_x[4] = {2000, 2003, 1998, 2001}, still_y[4] = {2010, 1995, 2004, 2000};
    xpt_cal_t got;
    CHECK(!xpt2046_fit_taps(native_x, native_y, still_x, still_y, 4, 240, 320, &got), "four taps in one spot are refused, not stored");
    int crossed_x[4] = {369, 3862, 369, 3862}, crossed_y[4] = {3820, 3820, 557, 557};
    CHECK(!xpt2046_fit_taps(native_x, native_y, crossed_x, crossed_y, 4, 240, 320, &got),
          "taps whose rows and columns cross are refused");
    CHECK(!xpt2046_fit_shown(native_x, native_y, still_x, still_y, 5, false, false, false, 240, 320, &got),
          "more taps than it holds are refused");

    uint16_t x, y;
    xpt_apply(&elecrow, 240, 320, 4095, 0, &x, &y);
    CHECK(x == 239 && y == 319, "a reading past the fitted edge clamps to the glass");
    xpt_cal_t bad = {100, 200, 100, 3000, 0};
    CHECK(!xpt_cal_ok(&bad), "a fit spanning under 400 counts is a slip");

    printf("%s\n", s_fail ? "xpt2046 fit: FAILED" : "xpt2046 fit: ok");
    return s_fail != 0;
}
