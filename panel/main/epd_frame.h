/* @req HW-23 @req UI-96 @req UI-102. The e-paper frame: LVGL draws L8, epd_frame_pack() hands the driver 1 bpp. Portable, so
 * panel/test/test_epd_frame.c and the host tier (plugin/host/board/host_board.c) run this exact code. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "epd_jd79676.h"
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

/* One wire byte from `count` (1..8) pixels; a missing pixel is white. Adds the grey pixels to *grey. */
static inline uint8_t epd_frame_byte(const uint8_t *pixels, int count, uint32_t *grey)
{
    uint8_t byte = 0;
    for (int pixel_index = 0; pixel_index < 8; pixel_index++) {
        uint8_t value = pixel_index < count ? pixels[pixel_index] : 255;
        *grey += value != 0 && value != 255;
        byte = (uint8_t) (byte << 1 | (value >= EPD_FRAME_MID));
    }
    return byte;
}

/* 0 and 255 map exactly; returns how many pixels were anything else. Eight black or eight white pixels, nearly
 * every byte of a drawn frame, are one test of two words. */
static inline uint32_t epd_frame_pack(const uint8_t *l8, int w, int h, uint8_t *out)
{
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_L8);
    uint32_t grey = 0;
    int whole = w & ~7;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = l8 + (size_t) y * stride;
        int x = 0;
        for (; x < whole; x += 8) {
            uint32_t low, high;
            memcpy(&low, s + x, 4);
            memcpy(&high, s + x + 4, 4);
            *out++ = (low | high) == 0 ? 0x00 : (low & high) == 0xffffffffu ? 0xff : epd_frame_byte(s + x, 8, &grey);
        }
        if (x < w) *out++ = epd_frame_byte(s + x, w - x, &grey);
    }
    return grey;
}

/* ---- tri-colour: LVGL draws RGB565, three inks, two planes. ---- */

/* EPD_INK_FOUR: black, white, yellow and red at once (JD79676, HW-228); the tables below index the first three only. */
typedef enum { EPD_INK_BW, EPD_INK_RED, EPD_INK_YELLOW, EPD_INK_FOUR } epd_ink_t;

/* lumilang/theme.json's palettes; panel/test/test_epd_frame.py holds the two equal. */
static const uint32_t EPD_INK_RGB[] = {0x000000, 0xc02020, 0xd8b020};
/* Colour plane bits flipped on the wire, per ink: 0 = 1 means coloured. Hypothesis, unseen on glass (HW-46). */
static const uint8_t EPD_COLOUR_PLANE_XOR[] = {0, 0, 0};

/* lv_color_to_u16()'s rounding, so a token compares equal to what LVGL wrote. */
#define EPD_RGB565(rgb) ((uint16_t) ((((rgb) >> 8) & 0xf800) | (((rgb) >> 5) & 0x07e0) | (((rgb) >> 3) & 0x001f)))

static inline void epd_frame_attach_colour(lv_display_t *d, void *buf, size_t bytes)
{
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_antialiasing(d, false);
    lv_display_set_buffers(d, buf, NULL, (uint32_t) bytes, LV_DISPLAY_RENDER_MODE_FULL);
}

static inline size_t epd_frame_bytes_colour(int w, int h)
{
    return (size_t) lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_RGB565) * (size_t) h;
}

/* white/black exact to `black` (1 = white), the ink exact to `colour` too (white in `black`); returns the pixels
 * that were none of the three, packed as the nearer of white and black. */
static inline uint32_t epd_frame_pack_colour(const uint8_t *rgb565, int w, int h, epd_ink_t ink, uint8_t *black,
                                             uint8_t *colour)
{
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) w, LV_COLOR_FORMAT_RGB565);
    const uint16_t c = EPD_RGB565(EPD_INK_RGB[ink]), k = EPD_RGB565(EPD_INK_RGB[EPD_INK_BW]);
    uint32_t other = 0;
    for (int y = 0; y < h; y++) {
        const uint16_t *s = (const uint16_t *) (rgb565 + (size_t) y * stride);
        for (int x = 0; x < w; x += 8) {
            uint8_t b = 0, p = 0;
            for (int i = 0; i < 8; i++) {
                uint16_t v = x + i < w ? s[x + i] : 0xffff;
                bool is_c = v == c, white = v == 0xffff || is_c;
                other += !white && v != k;
                white |= v != k && (v >> 11) + ((v >> 5 & 63) >> 1) + (v & 31) >= 48;
                b = (uint8_t) (b << 1 | white);
                p = (uint8_t) (p << 1 | is_c);
            }
            *black++ = b;
            *colour++ = p ^ EPD_COLOUR_PLANE_XOR[ink];
        }
    }
    return other;
}

/* ---- @req HW-251. 4 bpp colour: LVGL draws RGB565, each pixel goes as the nearest ink the glass shows. ---- */

/* epd_colour.h's inks in its order: black, white, yellow, red, blue, green, orange; the primaries, not the glass's measured shades. */
static const uint32_t EPD_INKS_RGB[] = {0x000000, 0xffffff, 0xffff00, 0xff0000, 0x0000ff, 0x00ff00, 0xff8000};
#define EPD_INK_COUNT (int) (sizeof EPD_INKS_RGB / sizeof EPD_INKS_RGB[0])

static inline size_t epd_frame_ink_bytes(int width, int height)
{
    return (size_t) width / 2 * (size_t) height;
}

/* The nearest of `inks` (one bit per ink) to an RGB565 value, by squared distance in 8-bit RGB; ties go to the lower ink. */
static inline uint8_t epd_frame_nearest_ink(uint16_t value, unsigned inks)
{
    int red = (value >> 11) * 255 / 31, green = (value >> 5 & 63) * 255 / 63, blue = (value & 31) * 255 / 31;
    uint8_t best = 1;
    int best_distance = 1 << 30;
    for (int ink = 0; ink < EPD_INK_COUNT; ink++) {
        if (!(inks >> ink & 1)) continue;
        int red_gap = red - (int) (EPD_INKS_RGB[ink] >> 16), green_gap = green - (int) (EPD_INKS_RGB[ink] >> 8 & 0xff);
        int blue_gap = blue - (int) (EPD_INKS_RGB[ink] & 0xff);
        int distance = red_gap * red_gap + green_gap * green_gap + blue_gap * blue_gap;
        if (distance < best_distance) {
            best_distance = distance;
            best = (uint8_t) ink;
        }
    }
    return best;
}

/* Two pixels a byte, the left in the high nibble; a run of one value is looked up once. Returns the pixels that were no ink exactly.
 * width is even: every glass with a table is (epd_colour.c). */
static inline uint32_t epd_frame_pack_inks(const uint8_t *rgb565, int width, int height, unsigned inks, uint8_t *out)
{
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) width, LV_COLOR_FORMAT_RGB565);
    uint32_t other = 0;
    uint16_t last = 0xffff;
    uint8_t last_ink = epd_frame_nearest_ink(last, inks);
    bool last_exact = (inks >> 1 & 1) != 0;
    for (int y = 0; y < height; y++) {
        const uint16_t *row = (const uint16_t *) (rgb565 + (size_t) y * stride);
        for (int x = 0; x < width; x += 2) {
            uint8_t pair = 0;
            for (int half = 0; half < 2; half++) {
                uint16_t value = row[x + half];
                if (value != last) {
                    last = value;
                    last_ink = epd_frame_nearest_ink(value, inks);
                    last_exact = EPD_RGB565(EPD_INKS_RGB[last_ink]) == value;
                }
                other += !last_exact;
                pair = (uint8_t) (pair << 4 | last_ink);
            }
            *out++ = pair;
        }
    }
    return other;
}

/* ---- four colours (JD79676): LVGL draws RGB565, epd_jd79676.h's codes two bits a pixel. @req HW-228 ---- */

/* Rows of (width + 3) / 4 bytes, the first pixel in the top bits. */
static inline size_t epd_frame_packed_bytes_four(int width, int height)
{
    return (size_t) (width + 3) / 4 * (size_t) height;
}

/* The ink nearest `value` in RGB565 space, each channel scaled to 5 bits. */
static inline uint8_t epd_frame_nearest_four(uint16_t value)
{
    const uint32_t inks[4] = {EPD_INK_RGB[EPD_INK_BW], 0xffffff, EPD_INK_RGB[EPD_INK_YELLOW], EPD_INK_RGB[EPD_INK_RED]};   /* code order */
    int red = value >> 11, green = (value >> 5 & 63) >> 1, blue = value & 31;
    uint8_t best = EPD_FOUR_WHITE;
    int best_distance = 1 << 30;   /* above any distance: three channels of at most 31 squared */
    for (uint8_t code = 0; code < 4; code++) {
        int ink_red = (int) (inks[code] >> 19), ink_green = (int) (inks[code] >> 11 & 31), ink_blue = (int) (inks[code] >> 3 & 31);
        int distance = (red - ink_red) * (red - ink_red) + (green - ink_green) * (green - ink_green) + (blue - ink_blue) * (blue - ink_blue);
        if (distance < best_distance) {
            best_distance = distance;
            best = code;
        }
    }
    return best;
}

/* The four inks exact to their codes; returns the pixels that were none of them, packed as the nearest ink. A pixel past
 * the row's end is white. */
static inline uint32_t epd_frame_pack_four(const uint8_t *rgb565, int width, int height, uint8_t *out)
{
    size_t stride = lv_draw_buf_width_to_stride((uint32_t) width, LV_COLOR_FORMAT_RGB565);
    const uint16_t black = EPD_RGB565(EPD_INK_RGB[EPD_INK_BW]), yellow = EPD_RGB565(EPD_INK_RGB[EPD_INK_YELLOW]),
                   red = EPD_RGB565(EPD_INK_RGB[EPD_INK_RED]);
    uint32_t other = 0;
    for (int y = 0; y < height; y++) {
        const uint16_t *row = (const uint16_t *) (rgb565 + (size_t) y * stride);
        for (int x = 0; x < width; x += 4) {
            uint8_t byte = 0;
            for (int pixel_index = 0; pixel_index < 4; pixel_index++) {
                uint16_t value = x + pixel_index < width ? row[x + pixel_index] : 0xffff;
                uint8_t code = value == 0xffff ? EPD_FOUR_WHITE : value == black ? EPD_FOUR_BLACK : value == yellow ? EPD_FOUR_YELLOW
                             : value == red ? EPD_FOUR_RED : (other++, epd_frame_nearest_four(value));
                byte = (uint8_t) (byte << 2 | code);
            }
            *out++ = byte;
        }
    }
    return other;
}
