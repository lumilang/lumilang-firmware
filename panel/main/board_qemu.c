/*
 * Board implementation for the QEMU esp32c3 machine.
 *
 * The Espressif QEMU fork exposes a virtual RGB framebuffer at 0x20000000
 * that shows up as a QEMU graphics console — which means the host can grab
 * it with a QMP `screendump`. esp_lcd_qemu_rgb wraps that as a standard
 * esp_lcd panel, so LVGL binds to it exactly as it would to a real panel.
 */
#include "board.h"

#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_qemu_rgb.h"
#include "esp_log.h"

#include "panel.h"

static const char *TAG = "board.qemu";

/* g_board_pointer used to be defined here, and that was the quiet reason a
 * real board could not be tapped: the pointer a wire drives is a property of
 * the control channel, not of the emulated framebuffer. It now lives in
 * ctrl_channel.c, which every backend compiles. This file still reads it, so
 * nothing about the bench changed. */

static esp_lcd_panel_handle_t s_panel;

/* How LVGL hands pixels to the panel.
 *
 * On real hardware, partial rendering into small SRAM bands is right: a flush
 * costs only its SPI transfer. Under QEMU it is pathological, because the
 * panel driver waits on a status bit that only clears inside a host display
 * refresh — so every band costs a full ~29 ms refresh interval. Six bands per
 * frame measured 189 ms, 92% of it spent waiting.
 *
 * Rendering straight into the emulator's framebuffer costs one present per
 * frame instead of six, and the buffer lives in QEMU's VRAM region at
 * 0x20000000 rather than device SRAM — so a screen-sized buffer here spends
 * none of the RAM budget a real board would have to find. 189 ms -> 6.9 ms.
 *
 * board_waveshare.c should use PARTIAL: on real silicon the trade-off flips. */
/* @req LAB-9 begin */
#define FB_MODE_PARTIAL 0
#define FB_MODE_DIRECT  1

#ifndef BOARD_FB_MODE
#define BOARD_FB_MODE FB_MODE_DIRECT
#endif

/* @req end */
#define FLUSH_LINES 40

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if BOARD_FB_MODE == FB_MODE_DIRECT
    /* Pixels are already in the framebuffer; only the last area of a frame
     * has to ask the emulator to present it. */
    if (lv_display_flush_is_last(disp)) {
        esp_lcd_rgb_qemu_refresh(s_panel);
    }
#else
    /* esp_lcd's draw_bitmap end coordinates are exclusive; LVGL's are inclusive. */
    esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1,
                              area->x2 + 1, area->y2 + 1, px_map);
#endif
    lv_display_flush_ready(disp);
}

esp_err_t board_display_init(lv_display_t **out_disp)
{
    const esp_lcd_rgb_qemu_config_t cfg = {
        .width  = BOARD_LCD_H_RES,
        .height = BOARD_LCD_V_RES,
        .bpp    = RGB_QEMU_BPP_16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_qemu(&cfg, &s_panel), TAG,
                        "no QEMU RGB panel (are we running under qemu-system-riscv32 -M esp32c3?)");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init");

    lv_display_t *disp = lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    ESP_RETURN_ON_FALSE(disp, ESP_ERR_NO_MEM, TAG, "lv_display_create");

    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);

#if BOARD_FB_MODE == FB_MODE_DIRECT
    void *fb = NULL;
    ESP_RETURN_ON_ERROR(esp_lcd_rgb_qemu_get_frame_buffer(s_panel, &fb), TAG, "framebuffer");
    lv_display_set_buffers(disp, fb, NULL,
                           BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    ESP_LOGI(TAG, "QEMU RGB panel up: %dx%d RGB565, direct into emulator VRAM",
             BOARD_LCD_H_RES, BOARD_LCD_V_RES);
#else
    static const size_t buf_bytes = BOARD_LCD_H_RES * FLUSH_LINES * sizeof(uint16_t);
    void *buf1 = malloc(buf_bytes);
    void *buf2 = malloc(buf_bytes);
    ESP_RETURN_ON_FALSE(buf1 && buf2, ESP_ERR_NO_MEM, TAG, "draw buffers");
    lv_display_set_buffers(disp, buf1, buf2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    ESP_LOGI(TAG, "QEMU RGB panel up: %dx%d RGB565, %d-line bands",
             BOARD_LCD_H_RES, BOARD_LCD_V_RES, FLUSH_LINES);
#endif

    lv_display_set_flush_cb(disp, flush_cb);
    *out_disp = disp;
    return ESP_OK;
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->point.x = g_board_pointer.x;
    data->point.y = g_board_pointer.y;
    data->state = g_board_pointer.pressed ? LV_INDEV_STATE_PRESSED
                                          : LV_INDEV_STATE_RELEASED;
}

esp_err_t board_touch_init(lv_indev_t **out_indev)
{
    lv_indev_t *indev = lv_indev_create();
    ESP_RETURN_ON_FALSE(indev, ESP_ERR_NO_MEM, TAG, "lv_indev_create");
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    ESP_LOGI(TAG, "virtual touch registered (driven by the sim control channel)");
    *out_indev = indev;
    return ESP_OK;
}

/* @req UI-18
 *
 * The emulated panel is a fixed virtual framebuffer over esp_lcd_qemu_rgb -
 * the rgb-bus case panel.h's own comment describes, and for the identical
 * reason: nothing here ever reads swap_xy/mirror_x/mirror_y or sends a
 * MADCTL-shaped command to anything, so there is no live path to offer.
 * Correctly never offering the control on the bench is the point, not a
 * gap - PANEL_SIM boots straight into whatever board.h fixed at build
 * time and always has. */
bool panel_orient_live_capable(const panel_config_t *c)
{
    (void) c;
    return false;
}

esp_err_t panel_orient_apply_live(bool swap_xy, bool mirror_x, bool mirror_y)
{
    (void) swap_xy;
    (void) mirror_x;
    (void) mirror_y;
    return ESP_ERR_NOT_SUPPORTED;
}

/* Nothing on this backend is configured from a swap_xy/mirror triple at all,
 * so there is no live orientation to report - which is the honest answer
 * here, and the one that stops a caller computing a next rotation from a
 * number this board never had. @req UI-18 */
bool panel_orient_current(bool *swap_xy, bool *mirror_x, bool *mirror_y)
{
    (void) swap_xy;
    (void) mirror_x;
    (void) mirror_y;
    return false;
}
