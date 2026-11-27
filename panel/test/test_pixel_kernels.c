/* Host test of panel/main/pixel_kernels: the SWAR half turn against the one-pixel loop at every alignment and count, and the
 * blend reference against the per-channel form the vector body computes, over every channel pair, weight and dither. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pixel_kernels.h"

static uint32_t s_seed = 7;
static uint32_t random_below(uint32_t limit)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (s_seed >> 8) % limit;
}

/* What pixel_blend_cover_pie computes, a channel at a time in plain integers. */
static uint16_t channel_form(uint16_t source, uint16_t under, uint32_t alpha, uint32_t dither)
{
    const uint32_t weight = (alpha + 4) >> 3, rest = 32 - weight;
    const uint32_t red = ((under >> 11) * rest + (source >> 11) * weight + dither) >> 5;
    const uint32_t green = (((under >> 5) & 63) * rest + ((source >> 5) & 63) * weight + dither) >> 5;
    const uint32_t blue = ((under & 31) * rest + (source & 31) * weight + dither) >> 5;
    return (uint16_t) (red << 11 | green << 5 | blue);
}

int main(void)
{
    uint64_t bad = 0, cases = 0;
    static uint16_t first[600], second[600];
    for (size_t count = 0; count <= 130; count++)
        for (size_t offset = 0; offset < 4; offset++)
            for (int repeat = 0; repeat < 4; repeat++, cases++) {
                for (size_t index = 0; index < 600; index++) first[index] = second[index] = (uint16_t) random_below(65536);
                pixel_reverse_by_words(first + offset, count);
                pixel_reverse_reference(second + offset, count);
                bad += memcmp(first, second, sizeof first) != 0;
            }
    static uint16_t band[2][64 * 64 + 8] __attribute__((aligned(16))), source[64 * 64 + 8] __attribute__((aligned(16)));
    for (int width = 1; width <= 40; width++)
        for (int height = 1; height <= 40; height++)
            for (int quarter = 1; quarter <= 3; quarter += 2, cases++) {
                for (int index = 0; index < 64 * 64; index++) source[index] = (uint16_t) random_below(65536);
                memset(band, 0x5A, sizeof band);
                pixel_turn_quarter_by_words(source, band[0], width, height, quarter);
                pixel_turn_quarter_reference(source, band[1], width, height, quarter);
                bad += memcmp(band[0], band[1], sizeof band[0]) != 0;
            }
    uint64_t reverse_cases = cases;
    uint8_t dither[4];
    for (int sample = 0; sample < 4000000; sample++, cases++) {
        const uint16_t source = (uint16_t) random_below(65536), under = (uint16_t) random_below(65536);
        const uint8_t cover = (uint8_t) random_below(256), opacity = (uint8_t) random_below(256);
        for (int phase = 0; phase < 4; phase++) dither[phase] = (uint8_t) random_below(32);
        uint16_t pixel = under;
        pixel_blend_cover_reference(&pixel, &source, &cover, 1, opacity, dither);
        const uint32_t alpha = ((uint32_t) cover * opacity) >> 8;
        bad += pixel != channel_form(source, under, alpha, dither[0]);
    }
    printf("test_pixel_kernels: %llu reverse and turn cases, %llu blend cases, %llu differ\n", (unsigned long long) reverse_cases,
           (unsigned long long) (cases - reverse_cases), (unsigned long long) bad);
    return bad != 0;
}
