/* @req HW-40. An XPT2046 resistive touch controller on the panel's SPI bus or its own (a board class that turns on CONFIG_BOARD_IO_TOUCH_SPI).
 *
 * Raw ADC counts are mapped to the glass by the configuration's tcal= fit; a board without one runs on
 * Elecrow's figures until the board-settings test fits it from its four taps (panel_confirm.c). */
#include "panel_xpt2046.h"

#if PANEL_HAS_XPT2046

#include "board_io_orient.h"
#include "esp_log.h"
#include "xpt2046_fit.h"
#include "xpt2046_press.h"

static const char *TAG = "xpt2046";

/* The driver reads X and Y, and reports a point, only from this z on: under all that a held press may sink to, so that the rule decides. */
_Static_assert(CONFIG_XPT2046_Z_THRESHOLD * 4 <= XPT2046_FLOOR_MIN * 3, "the driver hides presses the rule would take");

/* Elecrow's TFT_eSPI set {557, 3263, 369, 3493, rotate|invert_x} for rotation 1, moved to
 * the native frame of boards/dis03024h.yml (portrait, MADCTL MX). Per unit, unverified. */
static const xpt_cal_t XPT_DEFAULT = {.x0 = 369, .x1 = 3862, .y0 = 3820, .y1 = 557, .swap = 0};

static xpt_cal_t s_cal;
static int s_w, s_h;           /* the native frame */
static esp_lcd_touch_handle_t s_handle;
/* The press's counts summed, on the touch task; read from the LVGL task, where a torn pair costs one tap's average. */
static volatile int32_t s_sum_x, s_sum_y, s_samples;
/* @req HW-277. The touch task alone: the press rule, and what it made of the point the driver reported in this poll. */
static xpt2046_rule_t s_press;
static xpt2046_touch_t s_touch;
static bool s_judged;

static void to_native(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                      uint8_t *n, uint8_t max)
{
    (void) tp;
    (void) max;
    if (*n) {
        bool lifted = s_touch == XPT2046_UP;
        s_touch = xpt2046_press(&s_press, strength[0], x[0], y[0]);
        s_judged = true;
        if (lifted) {
            s_sum_x = s_sum_y = s_samples = 0;
        }
        if (s_touch == XPT2046_DOWN) {
            s_sum_x += x[0];
            s_sum_y += y[0];
            s_samples++;
        }
    }
    for (int point = 0; point < *n; point++) {
        xpt_apply(&s_cal, s_w, s_h, x[point], y[point], &x[point], &y[point]);
    }
}

xpt2046_touch_t panel_xpt2046_touch(void)
{
    if (!s_judged) {   /* no point: the driver still leaves the z it read */
        s_touch = xpt2046_press(&s_press, s_handle->data.coords[0].strength, 0, 0);
    }
    s_judged = false;
    return s_touch;
}

bool panel_xpt2046_counts(int *x, int *y)
{
    int32_t samples = s_samples;
    if (samples <= 0) {
        return false;
    }
    *x = (int) (s_sum_x / samples);
    *y = (int) (s_sum_y / samples);
    return true;
}

esp_err_t panel_xpt2046_open(const panel_config_t *c, const board_io_touch_spi_bus_t *own_bus, esp_lcd_touch_handle_t *out)
{
    bool across = board_io_touch_across(panel_touch_swapped(c), c->rotation_mount);   /* @req HW-191: as open_touch()'s maxima */
    s_w = across ? c->height : c->width;
    s_h = across ? c->width : c->height;
    const int *fit = c->touch_calibration;
    s_cal = (xpt_cal_t) {fit[0], fit[1], fit[2], fit[3], fit[4]};
    if (!xpt_cal_ok(&s_cal)) {
        s_cal = XPT_DEFAULT;
        ESP_LOGW(TAG, "no tcal for this panel: Elecrow's figures, another unit's, until the board-settings test fits it");
    }
    const board_io_touch_spi_t spi = {
        .own_bus = own_bus, .chip_select = c->touch_cs, .x_max = s_w, .y_max = s_h, .process_coordinates = to_native,
        .swap_xy = c->swap_xy, .mirror_x = c->mirror_x, .mirror_y = c->mirror_y,
    };
    esp_err_t error = board_io_touch_open_spi(BOARD_IO_TOUCH_XPT2046, &spi, out, NULL);
    if (error != ESP_OK) {
        return error;
    }
    s_handle = *out;
    return ESP_OK;
}

bool panel_xpt2046_calibrate(const int *x, const int *y, const int *raw_x, const int *raw_y, int fit[5])
{
    xpt_cal_t made;
    if (!s_handle || !xpt2046_fit_shown(x, y, raw_x, raw_y, 4, s_handle->config.flags.swap_xy,
                                        s_handle->config.flags.mirror_x, s_handle->config.flags.mirror_y, s_w, s_h, &made)) {
        return false;
    }
    s_cal = made;
    fit[0] = made.x0;
    fit[1] = made.x1;
    fit[2] = made.y0;
    fit[3] = made.y1;
    fit[4] = made.swap;
    ESP_LOGI(TAG, "fitted: tcal=%d,%d,%d,%d,%d", made.x0, made.x1, made.y0, made.y1, made.swap);
    return true;
}

#endif
