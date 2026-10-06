/* @req HW-23. The e-paper draw buffer's layout, portable so panel/test/test_epd_frame.c checks it
 * against real LVGL: an I1 buffer starts with its palette, then the pixel rows. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

#define EPD_PALETTE_BYTES (LV_COLOR_INDEXED_PALETTE_SIZE(LV_COLOR_FORMAT_I1) * sizeof(lv_color32_t))

/* Short of the palette, LVGL fails its first FULL redraw (lv_refr.c, LV_ASSERT_NULL). */
static inline size_t epd_frame_bytes(int w, int h)
{
    return (size_t) lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_I1) * (size_t) h
           + EPD_PALETTE_BYTES;
}

/* I1 first: set_buffers checks a FULL buffer against the format set at the time, and refuses silently. */
static inline void epd_frame_attach(lv_display_t *d, void *buf, size_t bytes)
{
    lv_display_set_color_format(d, LV_COLOR_FORMAT_I1);
    lv_display_set_buffers(d, buf, NULL, (uint32_t) bytes, LV_DISPLAY_RENDER_MODE_FULL);
}

static inline const uint8_t *epd_frame_pixels(const uint8_t *px)
{
    return px + EPD_PALETTE_BYTES;
}
