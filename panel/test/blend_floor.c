/* The raster's RGB565 spans and 8-bit mix, and LVGL's RGB565 mix, against the rounded-down mix of each channel.
 * test_blend_floor.py cuts the kernels verbatim into blend_floor_cut.inc and builds this; prints `@@FLOOR name pixels wrong`. @req UI-190 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t lv_opa_t;
#define LV_OPA_MIN 2
#define LV_OPA_MAX 253
#define LV_OPA_MIX2(first, second) (((int32_t) (first) * (second)) >> 8)
#define LV_ATTRIBUTE_FAST_MEM
#define PIXEL_METER_SPAN(count) ((void) (count))
static inline uint16_t lv_color_swap_16(uint16_t pixel) { return (uint16_t) (pixel >> 8 | pixel << 8); }

#include "blend_floor_cut.inc"

#define ROW 64
#define PAD 4

static uint64_t s_pixels, s_wrong;
static uint32_t s_seed = 20261126;

static uint32_t random_word(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return s_seed >> 8;
}

/* Every 6-bit pair in green, every 5-bit pair in red and blue (blue runs the other way) over 64 x 64 calls. */
static uint16_t colour_of(int level, bool front)
{
    const uint32_t five = (uint32_t) level >> 1;
    return (uint16_t) (five << 11 | (uint32_t) level << 5 | (front ? 31u - five : five));
}

static uint16_t swapped(uint16_t pixel) { return (uint16_t) (pixel >> 8 | pixel << 8); }

/* The specification: each channel of `front` over `under` at weight m = (alpha + 4) / 8 of 32, rounded down. */
static uint16_t floor_mix(uint16_t front, uint16_t under, uint32_t alpha)
{
    const uint32_t weight = (alpha + 4) >> 3;
    uint32_t mixed = 0;
    for (int field = 0; field < 3; field++) {
        const uint32_t shift = (const uint32_t[]) { 0, 5, 11 }[field], mask = field == 1 ? 63u : 31u;
        mixed |= ((((front >> shift) & mask) * weight + ((under >> shift) & mask) * (32 - weight)) >> 5) << shift;
    }
    return (uint16_t) mixed;
}

static void judge(const uint16_t *got, const uint16_t *front, const uint16_t *under, int count, uint32_t alpha)
{
    for (int index = 0; index < count; index++) s_wrong += got[index] != floor_mix(front[index], under[index], alpha);
    s_pixels += (uint64_t) count;
}

/* A span of `front[0]` at `alpha`, `offset` pixels into an aligned buffer, in either byte order. */
static void row(bool swap, const uint16_t *front, const uint16_t *under, int count, uint32_t alpha, int offset)
{
    static uint16_t buffer[ROW + 2 * PAD] __attribute__((aligned(16)));
    static uint16_t got[ROW], fronts[ROW];
    uint16_t *destination = buffer + PAD + offset;
    for (int index = 0; index < count; index++) {
        destination[index] = swap ? swapped(under[index]) : under[index];
        fronts[index] = front[0];
    }
    rast_span_565((uint8_t *) destination, count, front[0], (lv_opa_t) alpha, swap);
    for (int index = 0; index < count; index++) got[index] = swap ? swapped(destination[index]) : destination[index];
    judge(got, fronts, under, count, alpha);
}

static void span(const char *name, bool swap)
{
    s_pixels = s_wrong = 0;
    uint16_t front[ROW], under[ROW], flat[ROW];
    for (uint32_t alpha = 0; alpha < 256; alpha++) {
        for (int front_level = 0; front_level < 64; front_level++) {
            for (int index = 0; index < ROW; index++) front[index] = colour_of((front_level + index) & 63, true), under[index] = colour_of(index, false);
            for (int offset = 0; offset < 2; offset++) row(swap, front, under, ROW - offset, alpha, offset);
            for (int index = 0; index < ROW; index++) flat[index] = colour_of(front_level, false);
            row(swap, front, flat, ROW, alpha, 0);
        }
        for (int repeat = 0; repeat < 16; repeat++) {
            for (int index = 0; index < ROW; index++) front[index] = (uint16_t) random_word(), under[index] = (uint16_t) random_word();
            row(swap, front, under, ROW, alpha, repeat & 1);
        }
    }
    printf("@@FLOOR %s %llu %llu\n", name, (unsigned long long) s_pixels, (unsigned long long) s_wrong);
}

static void lvgl_mix(void)
{
    s_pixels = s_wrong = 0;
    for (uint32_t alpha = 0; alpha < 256; alpha++)
        for (int front_level = 0; front_level < 64; front_level++)
            for (int under_level = 0; under_level < 64; under_level++) {
                const uint16_t front = colour_of(front_level, true), under = colour_of(under_level, false);
                s_wrong += lv_color_16_16_mix_inlined(front, under, (uint8_t) alpha) != floor_mix(front, under, alpha);
                s_pixels++;
            }
    printf("@@FLOOR lvgl_rgb565 %llu %llu\n", (unsigned long long) s_pixels, (unsigned long long) s_wrong);
}

static void mix8(void)
{
    s_pixels = s_wrong = 0;
    for (uint32_t alpha = 0; alpha < 256; alpha++)
        for (uint32_t front = 0; front < 256; front++)
            for (uint32_t under = 0; under < 256; under++) {
                s_wrong += rast_mix8((uint8_t) front, (uint8_t) under, (lv_opa_t) alpha) != (front * alpha + under * (255 - alpha)) / 255;
                s_pixels++;
            }
    printf("@@FLOOR raster_8bit %llu %llu\n", (unsigned long long) s_pixels, (unsigned long long) s_wrong);
}

int main(void)
{
    span("raster_span", false);
    span("raster_span_swapped", true);
    lvgl_mix();
    mix8();
    printf("@@FLOOR done\n");
    return 0;
}
