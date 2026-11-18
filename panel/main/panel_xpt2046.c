/* @req HW-40. An XPT2046 resistive touch controller on the panel's own SPI bus (esp32 builds only).
 *
 * Raw ADC counts are mapped to the glass by the configuration's tcal= fit; a board without one runs on
 * Elecrow's figures until the board-settings test fits it from its four taps (panel_confirm.c). */
#include "panel_xpt2046.h"

#if __has_include("esp_lcd_touch_xpt2046.h")

#include "driver/spi_common.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_xpt2046.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "xpt2046_fit.h"

static const char *TAG = "xpt2046";

/* boards/dis03024h.yml touch.timing.freq_hz, from Elecrow's TFT_eSPI setup. */
#define XPT_SPI_HZ 600000
#define XPT2046_PRESS_GAP_US 100000   /* a sample this long after the last one starts a new press */

/* Elecrow's TFT_eSPI set {557, 3263, 369, 3493, rotate|invert_x} for rotation 1, moved to
 * the native frame of boards/dis03024h.yml (portrait, MADCTL MX). Per unit, unverified. */
static const xpt_cal_t XPT_DEFAULT = {.x0 = 369, .x1 = 3862, .y0 = 3820, .y1 = 557, .swap = 0};

static xpt_cal_t s_cal;
static int s_w, s_h;           /* the native frame */
static esp_lcd_touch_handle_t s_handle;
/* The press's counts summed, on the touch task; read from the LVGL task, where a torn pair costs one tap's average. */
static volatile int32_t s_sum_x, s_sum_y, s_samples;
static int64_t s_last_us;

static void to_native(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                      uint8_t *n, uint8_t max)
{
    (void) tp;
    (void) strength;
    (void) max;
    if (*n) {
        int64_t now = esp_timer_get_time();
        if (now - s_last_us > XPT2046_PRESS_GAP_US) {
            s_sum_x = s_sum_y = s_samples = 0;
        }
        s_last_us = now;
        s_sum_x += x[0];
        s_sum_y += y[0];
        s_samples++;
    }
    for (int point = 0; point < *n; point++) {
        xpt_apply(&s_cal, s_w, s_h, x[point], y[point], &x[point], &y[point]);
    }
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

esp_err_t panel_xpt2046_open(const panel_config_t *c, esp_lcd_touch_handle_t *out)
{
    esp_lcd_panel_io_spi_config_t io = ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(c->touch_cs);
    io.pclk_hz = XPT_SPI_HZ;
    esp_lcd_panel_io_handle_t tio = NULL;
    esp_err_t e = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST, &io, &tio);
    if (e != ESP_OK) {
        return e;
    }
    s_w = panel_touch_swapped(c) ? c->height : c->width;
    s_h = panel_touch_swapped(c) ? c->width : c->height;
    const int *fit = c->touch_calibration;
    s_cal = (xpt_cal_t) {fit[0], fit[1], fit[2], fit[3], fit[4]};
    if (!xpt_cal_ok(&s_cal)) {
        s_cal = XPT_DEFAULT;
        ESP_LOGW(TAG, "no tcal for this panel: Elecrow's figures, another unit's, until the board-settings test fits it");
    }
    esp_lcd_touch_config_t tp = {
        .x_max = s_w,
        .y_max = s_h,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,          /* polled, as every touch here */
        .process_coordinates = to_native,
        .flags = {.swap_xy = c->swap_xy, .mirror_x = c->mirror_x, .mirror_y = c->mirror_y},
    };
    e = esp_lcd_touch_new_spi_xpt2046(tio, &tp, out);
    if (e != ESP_OK) {
        esp_lcd_panel_io_del(tio);
        return e;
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
