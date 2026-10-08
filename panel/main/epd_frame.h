/* @req HW-23 @req UI-96. The e-paper frame: LVGL draws L8, epd_frame_pack() hands the driver 1 bpp. Portable, so
 * panel/test/test_epd_frame.c and the host tier (plugin/host/board/host_board.c) run this exact code. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

/* Where a value that is neither black nor white lands; reaching it is a fault counted, never the design. */
#define EPD_FRAME_MID 128

/* After lv_init(): before it, LVGL's stride is 0. */
static inline size_t epd_frame_bytes(int w, int h)
{
    return (size_t) lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_L8) * (size_t) h;
}

/* What the controller takes: rows of (w + 7) / 8 bytes, MSB first, 1 = white. */
static inline size_t epd_frame_packed_bytes(int w, int h)
{
    return (size_t) (w + 7) / 8 * (size_t) h;
}

/* L8 first: set_buffers checks a FULL buffer against the format set at the time, and refuses silently.
 * A 1-bit glass has no level for an edge, so edges are drawn whole. */
static inline void epd_frame_attach(lv_display_t *d, void *buf, size_t bytes)
{
    lv_display_set_color_format(d, LV_COLOR_FORMAT_L8);
    lv_display_set_antialiasing(d, false);
    lv_display_set_buffers(d, buf, NULL, (uint32_t) bytes, LV_DISPLAY_RENDER_MODE_FULL);
}

/* 0 and 255 map exactly; returns how many pixels were anything else. */
static inline uint32_t epd_frame_pack(const uint8_t *l8, int w, int h, uint8_t *out)
{
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_L8);
    uint32_t grey = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = l8 + (size_t) y * stride;
        for (int x = 0; x < w; x += 8) {
            uint8_t b = 0;
            for (int k = 0; k < 8; k++) {
                uint8_t v = x + k < w ? s[x + k] : 255;
                grey += v != 0 && v != 255;
                b = (uint8_t) (b << 1 | (v >= EPD_FRAME_MID));
            }
            *out++ = b;
        }
    }
    return grey;
}
