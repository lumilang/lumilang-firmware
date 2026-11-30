/* The one RGB565 colour fill, both byte orders: LVGL's fills (patch 0033) and LumiLang's spans inline it. A vector body
 * hooks in (LV_DRAW_SW_COLOR_FILL_RGB565) and equals this formula (colour_fill_exact). `area`, constant at each call: an
 * LVGL area mixes a run of equal pixels once and hooks as LVGL's did; a LumiLang span mixes every pixel. @req UI-95 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifndef LV_DRAW_SW_COLOR_FILL_RGB565
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(LV_DRAW_SW_ASM_CUSTOM) && LV_USE_DRAW_SW_ASM == LV_DRAW_SW_ASM_CUSTOM
#error "color_fill_rgb565.h before lv_blend_pie.h: include LVGL's draw-sw headers (lv_draw_sw.h) first, or the S3 vector hook is lost"
#endif
#define LV_DRAW_SW_COLOR_FILL_RGB565(pixels, width, height, stride, colour, opacity, area) false
#endif

#define COLOR_FILL_SPREAD 0x07E0F81Fu   /* RGB565's channels spread apart in 32 bits, each with room for its product */

typedef uint32_t __attribute__((may_alias)) color_fill_word_t;


/* `under` (spread) mixed toward the spread colour by `weight` (0..32). */
static inline __attribute__((always_inline)) uint16_t color_fill_mix(uint32_t spread, uint16_t ground, uint32_t weight)
{
    uint32_t under = ((uint32_t) ground | ((uint32_t) ground << 16)) & COLOR_FILL_SPREAD;
    uint32_t mixed = ((((spread - under) * weight) >> 5) + under) & COLOR_FILL_SPREAD;
    return (uint16_t) ((mixed >> 16) | mixed);
}

/* One row of `count` pixels set to `stored`, two a store; from 16 pixels eight stores a step, as LVGL's row did. */
static inline __attribute__((always_inline)) void color_fill_row_opaque(uint16_t *cursor, int32_t count, uint16_t stored)
{
    if (count <= 0) return;   /* an empty row writes nothing (colour_fill_empty) */
    uint32_t pair = (uint32_t) stored | ((uint32_t) stored << 16);
    if ((uintptr_t) cursor & 0x2) {   /* a 32-bit store needs a 4-byte address */
        *cursor++ = stored;
        count--;
    }
    color_fill_word_t *word = (color_fill_word_t *) cursor, *word_end = word + (count >> 1);
    if (count >= 16) {   /* the first step's eight words fit */
        do {
            word[0] = pair; word[1] = pair; word[2] = pair; word[3] = pair;
            word[4] = pair; word[5] = pair; word[6] = pair; word[7] = pair;
            word += 8;
        } while (word + 8 <= word_end);
    }
    while (word < word_end) *word++ = pair;   /* a pointer bound: 3 instructions a word on Xtensa and RISC-V, a count 5 */
    if (count & 1) *(uint16_t *) word = stored;
}

/* One pixel of `ground` mixed, in the byte order the target stores. */
static inline __attribute__((always_inline)) uint16_t color_fill_mix_stored(uint32_t spread, uint16_t ground, uint32_t weight,
                                                                           bool swapped)
{
    return swapped ? lv_color_swap_16(color_fill_mix(spread, lv_color_swap_16(ground), weight)) : color_fill_mix(spread, ground, weight);
}

/* One row mixed, every pixel. */
static inline __attribute__((always_inline)) void color_fill_row_mixed(uint16_t *pixels, int32_t width, uint32_t spread, uint32_t weight,
                                                                      bool swapped)
{
    for (int32_t column = 0; column < width; column++) pixels[column] = color_fill_mix_stored(spread, pixels[column], weight, swapped);
}

/* An area mixed, its rows `stride` bytes apart: a pixel equal to the last one mixed takes that result, across rows too,
 * as LVGL's own loop kept it, so a flat area mixes once. */
static inline __attribute__((always_inline)) void color_fill_area_runs(uint16_t *pixels, int32_t width, int32_t height,
                                                                      int32_t stride, uint32_t spread, uint32_t weight,
                                                                      bool swapped)
{
    uint16_t ground = (uint16_t) (pixels[0] - 1), result = 0;   /* the first pixel misses */
    do {
        uint16_t *cursor = pixels, *end = pixels + width;
        while (cursor < end) {
            if (*cursor != ground) {
                ground = *cursor;
                result = color_fill_mix_stored(spread, ground, weight, swapped);
            }
            do *cursor++ = result;
            while (cursor < end && *cursor == ground);
        }
        pixels = (uint16_t *) ((uint8_t *) pixels + stride);
    } while (--height > 0);
}

/* `height` rows of `width` pixels from `pixels`, `stride` bytes apart, under `colour` at `opacity`. */
static inline __attribute__((always_inline)) void color_fill_rgb565(uint16_t *pixels, int32_t width, int32_t height,
                                                                    int32_t stride, uint16_t colour, lv_opa_t opacity,
                                                                    bool swapped, bool area)
{
    if (!area) height = 1;   /* a span is one row, whatever was passed; its rows below bound an empty one */
    if (!swapped && LV_DRAW_SW_COLOR_FILL_RGB565(pixels, width, height, stride, colour, opacity, area)) return;   /* 16 px and more */
    if (area && (width <= 0 || height <= 0)) return;   /* an empty area writes nothing (colour_fill_empty) */
    if (stride == width * 2) {   /* back-to-back rows are one run; the hook above saw the rows LVGL's hooks saw */
        width *= height;
        height = 1;
    }
    if (opacity >= LV_OPA_MAX) {
        uint16_t stored = swapped ? lv_color_swap_16(colour) : colour;
        do {
            color_fill_row_opaque(pixels, width, stored);
            pixels = (uint16_t *) ((uint8_t *) pixels + stride);
        } while (--height > 0);
        return;
    }
    uint32_t spread = ((uint32_t) colour | ((uint32_t) colour << 16)) & COLOR_FILL_SPREAD, weight = ((uint32_t) opacity + 4) >> 3;
    if (area && swapped) color_fill_area_runs(pixels, width, height, stride, spread, weight, true);   /* each loop its byte order */
    else if (area) color_fill_area_runs(pixels, width, height, stride, spread, weight, false);
    else if (swapped) color_fill_row_mixed(pixels, width, spread, weight, true);   /* a span: one row */
    else color_fill_row_mixed(pixels, width, spread, weight, false);
}
