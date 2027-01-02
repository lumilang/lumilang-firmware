/* @req UI-27 @req WEB-17
 * The colour format a host render draws in - the board's own, set on the LVGL
 * display exactly as panel_display.c sets it - and its flushed pixels as RGB(A). */
#pragma once

#include <stdint.h>
#include <string.h>

#include "lvgl.h"

/* "rgb565" (or NULL): every LCD board. "i1": LVGL's own luminance threshold, no
 * dithering. "l8": LVGL's 8-bit grey; "epd" is the e-paper board's L8 frame
 * (epd_frame.h); "argb8888" straight alpha, for a page that shows through a screen. A 24-bit or 32-bit picture is the separate `--depth` debug build. */
static inline int fb_format_from(const char *s, lv_color_format_t *out)
{
    if (!s || !strcmp(s, "rgb565")) *out = LV_COLOR_FORMAT_NATIVE;
    else if (!strcmp(s, "rgb565-swapped")) *out = LV_COLOR_FORMAT_RGB565_SWAPPED;   /* a swap_bytes panel (HW-193) */
    else if (!strcmp(s, "i1")) *out = LV_COLOR_FORMAT_I1;
    else if (!strcmp(s, "l8") || !strcmp(s, "epd")) *out = LV_COLOR_FORMAT_L8;
    else if (!strcmp(s, "argb8888")) *out = LV_COLOR_FORMAT_ARGB8888;
    else return 0;
    return 1;
}

/* A draw buffer of `lines` rows: an indexed format's palette sits in front of the pixels. */
static inline size_t fb_band_bytes(lv_color_format_t cf, int w, int lines)
{
    return (size_t) lv_draw_buf_width_to_stride((uint32_t) w, cf) * (size_t) lines
           + LV_COLOR_INDEXED_PALETTE_SIZE(cf) * sizeof(lv_color32_t);
}

/* `n` RGB565 pixels as RGB(A), the 5/6 bits widened by replicating their high bits; `swapped` reads each as a
 * byte-swapped panel does (HW-193). */
static inline void fb_rgb565(const uint16_t *pixels, int count, uint8_t *out, int bytes, int swapped)   // namecheck: ok fb_, this file's prefix (fb_row, fb_flush)
{
    for (int x = 0; x < count; x++, out += bytes) {
        uint32_t value = swapped ? (uint32_t) ((pixels[x] >> 8) | ((pixels[x] & 0xff) << 8)) : pixels[x];
        uint32_t red = value >> 11, green = (value >> 5) & 0x3f, blue = value & 0x1f;
        out[0] = (uint8_t) (red << 3 | red >> 2);
        out[1] = (uint8_t) (green << 2 | green >> 4);
        out[2] = (uint8_t) (blue << 3 | blue >> 2);
        if (bytes == 4) out[3] = 0xff;
    }
}

/* `n` flushed pixels as 8-bit RGB (bpp 3) or RGBA (bpp 4). RGB565's 5/6 bits are
 * widened by replicating their high bits, as a panel does; a plain shift darkens. */
static inline void fb_row(lv_color_format_t cf, const uint8_t *src, int n, uint8_t *o, int bpp)
{
    switch (cf) {
    case LV_COLOR_FORMAT_I1:   /* MSB first, set = white (lv_draw_sw_blend_to_i1.c) */
    case LV_COLOR_FORMAT_L8:
        for (int x = 0; x < n; x++, o += bpp) {
            uint8_t v = cf == LV_COLOR_FORMAT_L8 ? src[x] : ((src[x >> 3] >> (7 - (x & 7))) & 1) * 0xff;
            o[0] = o[1] = o[2] = v;
            if (bpp == 4) o[3] = 0xff;
        }
        return;
    case LV_COLOR_FORMAT_RGB888:     /* lv_color_t: B,G,R, no fourth byte */
    case LV_COLOR_FORMAT_XRGB8888:
    case LV_COLOR_FORMAT_ARGB8888:   /* lv_color32_t: B,G,R,A */
        for (int x = 0; x < n; x++, o += bpp, src += cf == LV_COLOR_FORMAT_RGB888 ? 3 : 4) {
            o[0] = src[2];
            o[1] = src[1];
            o[2] = src[0];
            if (bpp == 4) o[3] = cf == LV_COLOR_FORMAT_ARGB8888 ? src[3] : 0xff;
        }
        return;
    default:
        fb_rgb565((const uint16_t *) src, n, o, bpp, cf == LV_COLOR_FORMAT_RGB565_SWAPPED);
    }
}

/* A flushed area into an RGB(A) frame `fw` pixels wide: an I1 area's x is whole bytes, and may run past the glass. */
static inline void fb_flush(lv_color_format_t cf, const lv_area_t *a, const uint8_t *px, uint8_t *frame, int fw, int bpp)
{
    int aw = (int) lv_area_get_width(a);
    int n = (a->x2 < fw ? a->x2 + 1 : fw) - a->x1;
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t) aw, cf);
    px += LV_COLOR_INDEXED_PALETTE_SIZE(cf) * sizeof(lv_color32_t);
    for (int y = a->y1; y <= a->y2; y++, px += stride)
        fb_row(cf, px, n, frame + ((size_t) y * fw + a->x1) * bpp, bpp);
}
