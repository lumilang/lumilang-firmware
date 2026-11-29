/* Pixel kernels (panel/main/pixel_kernels) on QEMU esp32s3 and esp32c3: every body against its scalar reference over random
 * widths, alignments, coverage and opacities, the whole buffer compared, and the instructions each takes (-icount). */
#include <stdio.h>
#include <string.h>
#include "pixel_kernels.h"

#ifndef VECTOR_CASES
#define VECTOR_CASES 400
#endif
#define PIXELS 1024

static uint16_t s_destination[2][PIXELS + 64] __attribute__((aligned(16))), s_source[PIXELS + 64] __attribute__((aligned(16)));
static uint8_t s_cover[PIXELS + 64] __attribute__((aligned(16)));
static uint32_t s_seed = 20261124;

static uint32_t random_below(uint32_t limit)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (s_seed >> 8) % limit;
}

static inline uint32_t instructions(void)
{
    uint32_t value;
#if defined(__riscv) && CONFIG_IDF_TARGET_ESP32P4
    __asm__ volatile("csrr %0, mcycle" : "=r"(value));   /* glass: cycles at 360 MHz, not instructions */
#elif defined(__riscv)
    __asm__ volatile("csrr %0, minstret" : "=r"(value));
#else
    __asm__ volatile("rsr.icount %0" : "=a"(value));
#endif
    return value;
}
/* ICOUNT counts only inside a region: past 2^32 - 1 it raises a debug exception the panic re-raises on every instruction. */
static inline uint32_t region_open(void)
{
#if !defined(__riscv)
    __asm__ volatile("movi a2, 0\n wsr.icount a2\n movi a2, 15\n wsr.icountlevel a2\n isync" ::: "a2");
#endif
    return instructions();
}
static inline uint32_t region_close(uint32_t start)
{
    const uint32_t used = instructions() - start;
#if !defined(__riscv)
    __asm__ volatile("movi a2, 0\n wsr.icountlevel a2\n isync" ::: "a2");
#endif
    return used;
}

enum { BLEND, REVERSE, KINDS };
static const char *const NAME[KINDS] = { "blend_cover", "reverse" };
static uint64_t s_cost[KINDS][2], s_pixels[KINDS];
static uint32_t s_cases[KINDS], s_vector_cases[KINDS], s_bad[KINDS];

/* Random inputs: the destination (noise, a ramp, or runs), the source and the coverage, from the same seed in every build. */
static void blend_inputs(void)
{
    const int kind = (int) random_below(3);
    for (int32_t index = 0; index < PIXELS + 64; index++) {
        s_destination[0][index] = kind == 0 ? (uint16_t) random_below(65536) : (uint16_t) (index * 77);
        s_source[index] = (uint16_t) random_below(65536);
        s_cover[index] = kind == 2 ? (uint8_t) (random_below(8) ? (random_below(2) ? 255 : 0) : random_below(256)) : (uint8_t) random_below(256);
    }
    memcpy(s_destination[1], s_destination[0], sizeof s_destination[0]);
}

static void blend_bad(int32_t count, int32_t offset, int congruent, uint8_t opacity, int32_t source_offset, int32_t cover_offset)
{
    int32_t at = 0;
    while (s_destination[0][at] == s_destination[1][at]) at++;
    const int32_t pixel = at - offset;
    printf("@@VECTOR bad blend_cover count %ld offset %ld congruent %d opacity %u: pixel %ld body %04x reference %04x source %04x cover %u\n", (long) count,
           (long) offset, congruent, opacity, (long) pixel, s_destination[0][at], s_destination[1][at], pixel >= 0 ? s_source[source_offset + pixel] : 0,
           pixel >= 0 ? s_cover[cover_offset + pixel] : 0);
}

static void blend_case(int32_t count, int32_t head, int32_t opacity_pick)
{
    /* A congruent row (source and cover placed to the destination's alignment) most of the time, an odd one else. */
    const int congruent = random_below(8) != 0;
    const int32_t offset = head & 7, source_offset = congruent ? offset : (int32_t) random_below(16), cover_offset = congruent ? offset : (int32_t) random_below(16);
    uint8_t dither[4], opacity = opacity_pick >= 0 ? (uint8_t) opacity_pick : (uint8_t) random_below(256);
    for (int index = 0; index < 4; index++) dither[index] = (uint8_t) (random_below(2) ? random_below(32) : (uint32_t) (index * 8 + 1));
    blend_inputs();
    uint16_t *first = &s_destination[0][offset], *second = &s_destination[1][offset];
    uint32_t before = region_open();
    pixel_blend_cover(first, s_source + source_offset, s_cover + cover_offset, count, opacity, dither);
    s_cost[BLEND][1] += region_close(before);
    before = region_open();
    pixel_blend_cover_reference(second, s_source + source_offset, s_cover + cover_offset, count, opacity, dither);
    s_cost[BLEND][0] += region_close(before);
    s_cases[BLEND]++;
    s_pixels[BLEND] += (uint64_t) count;
    s_vector_cases[BLEND] += count >= 24 && pixel_blend_cover_congruent(first, s_source + source_offset, s_cover + cover_offset);
    if (memcmp(s_destination[0], s_destination[1], sizeof s_destination[0]) && s_bad[BLEND]++ < 3)
        blend_bad(count, offset, congruent, opacity, source_offset, cover_offset);
}

static void reverse_case(int32_t count, int32_t offset)
{
    for (int32_t index = 0; index < PIXELS + 64; index++) s_destination[0][index] = (uint16_t) random_below(65536);
    memcpy(s_destination[1], s_destination[0], sizeof s_destination[0]);
    uint32_t before = region_open();
    pixel_reverse_by_words(&s_destination[0][offset], (size_t) count);
    s_cost[REVERSE][1] += region_close(before);
    before = region_open();
    pixel_reverse_reference(&s_destination[1][offset], (size_t) count);
    s_cost[REVERSE][0] += region_close(before);
    s_cases[REVERSE]++;
    s_pixels[REVERSE] += (uint64_t) count;
    s_vector_cases[REVERSE] += !(count & 1) && !(offset & 1);
    if (memcmp(s_destination[0], s_destination[1], sizeof s_destination[0])) {
        if (s_bad[REVERSE]++ < 5) printf("@@VECTOR bad reverse count %ld offset %ld\n", (long) count, (long) offset);
    }
}

static uint16_t s_band[2][24480] __attribute__((aligned(16))), s_turned[2][24480] __attribute__((aligned(16)));

/* Long congruent rows and a whole 480 x 51 band: the cost a draw sees, apart from the short rows of the random cases. */
static void benchmark(void)
{
    static const int16_t WIDTHS[] = { 16, 24, 32, 64, 128, 480 };
    uint8_t dither[4] = { 1, 17, 5, 21 };
    for (int32_t index = 0; index < PIXELS + 64; index++) {
        s_source[index] = (uint16_t) random_below(65536);
        s_cover[index] = (uint8_t) random_below(256);
    }
    for (int width = 0; width < (int) (sizeof WIDTHS / sizeof WIDTHS[0]); width++) {
        uint64_t body = 0, reference = 0;
        for (int repeat = 0; repeat < 32; repeat++) {
            memcpy(s_destination[0], s_source, sizeof s_destination[0]);
            memcpy(s_destination[1], s_destination[0], sizeof s_destination[0]);
            uint32_t before = region_open();
            pixel_blend_cover(s_destination[0], s_source + 8, s_cover, WIDTHS[width], 200, dither);
            body += region_close(before);
            before = region_open();
            pixel_blend_cover_reference(s_destination[1], s_source + 8, s_cover, WIDTHS[width], 200, dither);
            reference += region_close(before);
            if (memcmp(s_destination[0], s_destination[1], sizeof s_destination[0])) s_bad[BLEND]++;
        }
        printf("@@VECTOR bench blend_cover width %d px %d instr body %llu reference %llu\n", WIDTHS[width], WIDTHS[width] * 32, (unsigned long long) body,
               (unsigned long long) reference);
    }
    for (size_t index = 0; index < 24480; index++) s_band[0][index] = s_band[1][index] = (uint16_t) random_below(65536);
    uint32_t before = region_open();
    pixel_reverse_by_words(s_band[0], 24480);
    const uint32_t body = region_close(before);
    before = region_open();
    pixel_reverse_reference(s_band[1], 24480);
    const uint32_t reference = region_close(before);
    s_bad[REVERSE] += memcmp(s_band[0], s_band[1], sizeof s_band[0]) != 0;
    for (int height = 50; height <= 51; height++)
        for (int quarter = 1; quarter <= 3; quarter += 2) {
            before = region_open();
            pixel_turn_quarter_by_words(s_band[0], s_turned[0], 480, height, quarter);
            const uint32_t turn_body = region_close(before);
            before = region_open();
            pixel_turn_quarter_reference(s_band[0], s_turned[1], 480, height, quarter);
            const uint32_t turn_reference = region_close(before);
            s_bad[REVERSE] += memcmp(s_turned[0], s_turned[1], sizeof s_turned[0]) != 0;
            printf("@@VECTOR bench turn_quarter band 480x%d quarter %d px %d instr body %lu reference %lu\n", height, quarter, 480 * height,
                   (unsigned long) turn_body, (unsigned long) turn_reference);
        }
    printf("@@VECTOR bench reverse band 480x51 px 24480 instr body %lu reference %lu\n", (unsigned long) body, (unsigned long) reference);
}

void app_main(void)
{
    static const int16_t WIDTHS[] = { 1, 2, 3, 7, 8, 9, 15, 16, 17, 23, 24, 25, 31, 32, 33, 47, 48, 49, 63, 64, 65, 127, 128, 129, 479, 480 };
    static const int16_t OPACITIES[] = { 0, 1, 2, 3, 4, 5, 11, 12, 13, 124, 127, 128, 250, 251, 252, 253, 254, 255 };
    int cases = 0;
    for (int width = 0; width < (int) (sizeof WIDTHS / sizeof WIDTHS[0]); width++)
        for (int offset = 0; offset < 8; offset++, cases++) {
            blend_case(WIDTHS[width], offset, OPACITIES[(width + offset) % (int) (sizeof OPACITIES / sizeof OPACITIES[0])]);
            reverse_case(WIDTHS[width], offset);
        }
    for (; cases < VECTOR_CASES; cases++) {
        blend_case(1 + (int32_t) random_below(random_below(4) ? 96 : 480), (int32_t) random_below(8), -1);
        reverse_case(1 + (int32_t) random_below(random_below(4) ? 96 : 480), (int32_t) random_below(8));
    }
    benchmark();
    uint32_t bad = 0;
    for (int kind = 0; kind < KINDS; kind++) {
        bad += s_bad[kind];
        printf("@@VECTOR %s cases %lu bad %lu vector_cases %lu px %llu instr body %llu reference %llu\n", NAME[kind], (unsigned long) s_cases[kind],
               (unsigned long) s_bad[kind], (unsigned long) s_vector_cases[kind], (unsigned long long) s_pixels[kind],
               (unsigned long long) s_cost[kind][1], (unsigned long long) s_cost[kind][0]);
    }
    printf("@@VECTOR done bad %lu\n", (unsigned long) bad);
    for (;;) { }
}
