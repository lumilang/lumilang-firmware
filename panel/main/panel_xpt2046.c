/* @req HW-40. An XPT2046 resistive touch controller on the panel's own SPI bus (esp32 builds only).
 *
 * Raw ADC counts are fitted to the glass by three taps (xpt2046_fit.h) on a first boot or a
 * boot with the screen held, and kept in `prefs`. A board nobody taps keeps Elecrow's figures. */
#include "panel_xpt2046.h"

#if __has_include("esp_lcd_touch_xpt2046.h")

#include "driver/spi_common.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_xpt2046.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xpt2046_fit.h"

static const char *TAG = "xpt2046";

/* boards/dis03024h.yml touch.timing.freq_hz, from Elecrow's TFT_eSPI setup. */
#define XPT_SPI_HZ 600000
/* The first target waits this long; a board nobody touches carries on with the default. */
#define XPT_FIRST_TAP_MS 20000
#define XPT_TAP_MS 60000
#define XPT_INSET 20           /* px from the edge to a target's centre */
#define XPT_ARM 10             /* half a target's cross, px */

/* Elecrow's TFT_eSPI set {557, 3263, 369, 3493, rotate|invert_x} for rotation 1, moved to
 * the native frame of boards/dis03024h.yml (portrait, MADCTL MX). Per unit, unverified. */
static const xpt_cal_t XPT_DEFAULT = {.x0 = 369, .x1 = 3862, .y0 = 3820, .y1 = 557, .swap = 0};

static xpt_cal_t s_cal;
static int s_w, s_h;           /* the native frame */
static bool s_raw;             /* calibrating: hand counts through untouched */

static void to_native(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                      uint8_t *n, uint8_t max)
{
    (void) tp;
    (void) strength;
    (void) max;
    for (int i = 0; !s_raw && i < *n; i++) {
        xpt_apply(&s_cal, s_w, s_h, x[i], y[i], &x[i], &y[i]);
    }
}

/* A fit in NVS that is one: a blob that fails xpt_cal_ok() counts as none, so the taps are asked for. */
static bool stored_fit(xpt_cal_t *out)
{
    int k[5];
    xpt_cal_t f;
    if (!panel_pref_tcal_load(k)) {
        return false;
    }
    f = (xpt_cal_t) {k[0], k[1], k[2], k[3], k[4]};
    if (xpt_cal_ok(&f)) {
        *out = f;
    }
    return xpt_cal_ok(&f);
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
    s_w = c->swap_xy ? c->height : c->width;
    s_h = c->swap_xy ? c->width : c->height;
    if (!stored_fit(&s_cal)) {
        s_cal = XPT_DEFAULT;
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
    }
    return e;
}

/* ---- the three taps ----------------------------------------------------- */

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    uint16_t *buf;             /* DMA-capable, one native row of pixels */
    int w, h;                  /* the frame drawn in: the panel's configured one */
} xpt_ui_t;

/* A queued SPI colour transfer still reads its buffer; a command waits them out. */
static void drain(const xpt_ui_t *u)
{
    esp_lcd_panel_io_tx_param(u->io, 0x00, NULL, 0);       /* NOP */
}

static void fill(const xpt_ui_t *u, int x, int y, int w, int h, uint16_t px)
{
    drain(u);
    for (int i = 0; i < w; i++) {
        u->buf[i] = px;
    }
    for (int r = 0; r < h; r++) {
        esp_lcd_panel_draw_bitmap(u->panel, x, y + r, x + w, y + r + 1, u->buf);
        drain(u);
    }
}

static void cross(const xpt_ui_t *u, int x, int y, uint16_t px)
{
    fill(u, x - XPT_ARM, y, 2 * XPT_ARM + 1, 1, px);
    fill(u, x, y - XPT_ARM, 1, 2 * XPT_ARM + 1, px);
}

/* One raw sample, or false when nothing presses. */
static bool sample(esp_lcd_touch_handle_t tp, int *rx, int *ry)
{
    esp_lcd_touch_point_data_t p;
    uint8_t n = 0;
    esp_lcd_touch_read_data(tp);
    if (esp_lcd_touch_get_data(tp, &p, &n, 1) != ESP_OK || !n) {
        return false;
    }
    *rx = p.x;
    *ry = p.y;
    return true;
}

/* A tap: eight presses in a row averaged, then a release. False on timeout. */
static bool tap(esp_lcd_touch_handle_t tp, int ms, int *rx, int *ry)
{
    int sx = 0, sy = 0, n = 0;
    for (int t = 0; t < ms && n < 8; t += 20) {
        int x, y;
        if (sample(tp, &x, &y)) {
            sx += x;
            sy += y;
            n++;
        } else {
            sx = sy = n = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (n < 8) {
        return false;
    }
    *rx = sx / n;
    *ry = sy / n;
    for (int quiet = 0; quiet < 10;) {
        int x, y;
        quiet = sample(tp, &x, &y) ? 0 : quiet + 1;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return true;
}

/* The configured frame's point (x, y) in the native frame: esp_lcd_touch mirrors, then swaps. */
static void configured_to_native(const panel_config_t *c, int x, int y, int *nx, int *ny)
{
    if (c->swap_xy) {
        int t = x;
        x = y;
        y = t;
    }
    *nx = c->mirror_x ? s_w - x : x;
    *ny = c->mirror_y ? s_h - y : y;
}

static bool held(esp_lcd_touch_handle_t tp)
{
    int x, y, n = 0;
    for (int i = 0; i < 10; i++) {
        n += sample(tp, &x, &y);
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    return n >= 8;
}

static bool run_taps(const panel_config_t *c, const xpt_ui_t *u, esp_lcd_touch_handle_t tp, xpt_cal_t *out)
{
    const int px[3] = {XPT_INSET, u->w - 1 - XPT_INSET, XPT_INSET};
    const int py[3] = {XPT_INSET, XPT_INSET, u->h - 1 - XPT_INSET};
    int nx[3], ny[3], rx[3], ry[3];
    for (int i = 0; i < 3; i++) {
        cross(u, px[i], py[i], 0xFFFF);
        ESP_LOGI(TAG, "tap the cross at %d,%d", px[i], py[i]);
        if (!tap(tp, i ? XPT_TAP_MS : XPT_FIRST_TAP_MS, &rx[i], &ry[i])) {
            return false;
        }
        cross(u, px[i], py[i], 0x0000);
        configured_to_native(c, px[i], py[i], &nx[i], &ny[i]);
        ESP_LOGI(TAG, "tap %d: raw %d,%d at native %d,%d", i, rx[i], ry[i], nx[i], ny[i]);
    }
    return xpt_fit(nx, ny, rx, ry, s_w, s_h, out);
}

void panel_xpt2046_settle(const panel_config_t *c, esp_lcd_panel_handle_t panel,
                          esp_lcd_panel_io_handle_t io, esp_lcd_touch_handle_t tp)
{
    xpt_cal_t was;
    bool stored = stored_fit(&was);
    s_raw = true;
    esp_lcd_touch_set_mirror_x(tp, false);
    esp_lcd_touch_set_mirror_y(tp, false);
    esp_lcd_touch_set_swap_xy(tp, false);
    bool again = stored && held(tp);
    if (stored && !again) {
        ESP_LOGI(TAG, "fit from NVS: x %d..%d y %d..%d swap %d (hold the screen at boot to redo it)",
                 s_cal.x0, s_cal.x1, s_cal.y0, s_cal.y1, s_cal.swap);
    } else {
        xpt_ui_t u = {.panel = panel, .io = io, .w = c->width, .h = c->height,
                      .buf = heap_caps_malloc((size_t) (c->width > c->height ? c->width : c->height) * 2,
                                              MALLOC_CAP_DMA)};
        xpt_cal_t fit;
        ESP_LOGI(TAG, "%s: tap the three crosses as they appear", again ? "the screen was held" : "no fit for this panel yet");
        if (u.buf) {
            fill(&u, 0, 0, u.w, u.h, 0x0000);
            panel_display_backlight(true);
        }
        if (u.buf && run_taps(c, &u, tp, &fit)) {
            s_cal = fit;
            int v[5] = {fit.x0, fit.x1, fit.y0, fit.y1, fit.swap};
            esp_err_t e = panel_pref_tcal_store(v);
            ESP_LOGI(TAG, "fitted: x %d..%d y %d..%d swap %d, %s", fit.x0, fit.x1, fit.y0, fit.y1, fit.swap,
                     e == ESP_OK ? "kept" : esp_err_to_name(e));
        } else {
            ESP_LOGW(TAG, "no fit from taps - touch runs on %s until one is made",
                     stored ? "the one in NVS" : "Elecrow's default, which is another unit's");
        }
        if (u.buf) {
            fill(&u, 0, 0, u.w, u.h, 0x0000);
            panel_display_backlight(false);
            heap_caps_free(u.buf);
        }
    }
    esp_lcd_touch_set_mirror_x(tp, c->mirror_x);
    esp_lcd_touch_set_mirror_y(tp, c->mirror_y);
    esp_lcd_touch_set_swap_xy(tp, c->swap_xy);
    s_raw = false;
}

#endif
