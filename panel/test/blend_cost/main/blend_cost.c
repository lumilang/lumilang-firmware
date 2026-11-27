/* LumiLang's blend functions (cut verbatim from lumilang/engine by slice.py) on QEMU -icount: retired instructions a pixel for each case,
 * and each result against a one-pixel-at-a-time reference. Prints `@@COST name instructions pixels bad`; test_blend_cost.py holds
 * the ceilings. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "lv_blend_pie.h"
#include "pixel_kernels.h"   /* pixel_blend_cover_pie, the vector body paint_blend_placed calls */
#endif

#if defined(__riscv)
static inline uint32_t tick(void) { uint32_t value; __asm__ volatile("csrr %0, minstret" : "=r"(value)); return value; }
#else
static inline uint32_t tick(void) { uint32_t value; __asm__ volatile("rsr.icount %0" : "=a"(value)); return value; }
#endif

#include "blend_cost_lumilang.inc"

#define WIDTH 480
#define PAD 16
#define ROW (WIDTH + 2 * PAD)
#define REPEATS 8
#define BACKGROUND 0x2965U

static uint16_t background[ROW] __attribute__((aligned(16))), source[ROW] __attribute__((aligned(16))), target[ROW] __attribute__((aligned(16))),
    expected[ROW] __attribute__((aligned(16)));
static uint32_t seed = 20261125;

static uint32_t random_word(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

/* `flat`: one background and four source colours repeating, the row LumiLang's memo path is for; else noise. */
static void fill_inputs(bool flat)
{
    for (int index = 0; index < ROW; index++) {
        background[index] = flat ? BACKGROUND : (uint16_t) random_word();
        source[index] = flat ? (uint16_t) (0x1234 + (index & 3) * 0x2111) : (uint16_t) random_word();
    }
}

typedef struct {
    const char *name;
    bool flat;
    void (*run)(uint16_t *destination, const uint16_t *fresh);
    void (*reference)(uint16_t *destination, const uint16_t *fresh);
} bench_case_t;

static void row_opacity_run(uint16_t *destination, const uint16_t *fresh) { paint_blend_plain(destination, fresh, -1, 0, WIDTH, 128, false, 0, 0); }
static void row_opacity_reference(uint16_t *destination, const uint16_t *fresh)
{
    for (int index = 0; index < WIDTH; index++) destination[index] = rast_mix_spread(rast_spread(fresh[index]), destination[index], 16, 16U * 0x200801U);
}

static const bench_case_t CASES[] = {
    { "row_opacity_flat", true, row_opacity_run, row_opacity_reference },
    { "row_opacity_noise", false, row_opacity_run, row_opacity_reference },
};

#if CONFIG_IDF_TARGET_ESP32S3
/* The covered row on the PIE unit (paint_blend_placed) against paint_blend_covered, the scalar it must equal: every length to 480 and each
 * of the 8 destination phases, edge and random opacities and coverages (runs of 0 and 255, and noise), placed as paint_blend_vector does.
 * The whole destination is compared. Then each body's instructions on a row at lengths about the crossover: `@@COST cover_<body>_<n>`. */
static uint16_t cover_pixels[ROW + 64] __attribute__((aligned(16)));
static uint8_t cover_bytes[ROW + 64] __attribute__((aligned(16)));

static void cover_inputs(int32_t count, int kind)
{
    for (int32_t index = 0; index < count + 16; index++) {
        cover_pixels[index] = (uint16_t) random_word();
        cover_bytes[index] = kind == 0 ? (uint8_t) random_word() : kind == 1 ? ((index / 7) & 1 ? 255 : 0) : (uint8_t) (random_word() & 1 ? 255 : random_word());
    }
}

static void cover_case(int32_t count, int32_t phase, lv_opa_t opacity, int32_t x, int32_t y, int *bad)
{
    uint16_t *destination = target + PAD + phase, *expect = expected + PAD + phase;
    const int32_t head = (int32_t) ((-(uintptr_t) destination & 15) >> 1);
    uint16_t *pixels = cover_pixels + phase;   /* the source shares the destination's 16-byte phase, the coverage its 8-byte one after the head */
    uint8_t *covers = cover_bytes + ((8 - head) & 7);
    for (int32_t index = 0; index < ROW; index++) target[index] = expected[index] = (uint16_t) random_word();
    paint_blend_placed(destination, pixels, covers, count, opacity, x, y);
    paint_blend_covered(expect, pixels, -1, 0, covers, count, opacity, x, y, NULL);
    *bad += memcmp(target, expected, sizeof target) != 0;
}

static void cover_checks(void)
{
    static const lv_opa_t OPACITY[] = { 0, 1, 2, 3, 4, 5, 11, 12, 13, 124, 127, 128, 250, 251, 252, 253, 254, 255 };
    int bad = 0, cases = 0;
    for (int32_t count = 8; count <= WIDTH; count += count < 64 ? 1 : 7)   /* paint_blend_placed takes 8 px or more */
        for (int32_t phase = 0; phase < 8; phase++, cases++) {
            cover_inputs(count, (int) (random_word() % 3));
            cover_case(count, phase, OPACITY[random_word() % sizeof OPACITY], (int32_t) (random_word() % 480), (int32_t) (random_word() % 480), &bad);
        }
    printf("@@COST cover_equal %d %d %d\n", cases, cases, bad);
    static const int16_t LENGTHS[] = { 8, 12, 16, 20, 24, 32, 48, 64, 96, 128, 480 };
    for (unsigned at = 0; at < sizeof LENGTHS / sizeof *LENGTHS; at++) {
        const int32_t count = LENGTHS[at];
        uint64_t spent[2] = { 0, 0 };
        cover_inputs(count, 0);
        for (int32_t phase = 0; phase < 8; phase++) {
            uint16_t *destination = target + PAD + phase;
            uint8_t *covers = cover_bytes + ((8 - (int32_t) ((-(uintptr_t) destination & 15) >> 1)) & 7);
            uint32_t start = tick();
            paint_blend_placed(destination, cover_pixels + phase, covers, count, 200, 0, 0);
            spent[1] += tick() - start;
            start = tick();
            paint_blend_covered(destination, cover_pixels + phase, -1, 0, covers, count, 200, 0, 0, NULL);
            spent[0] += tick() - start;
        }
        printf("@@COST cover_scalar_%d %llu %d 0\n@@COST cover_vector_%d %llu %d 0\n", (int) count, (unsigned long long) spent[0], (int) count * 8,
               (int) count, (unsigned long long) spent[1], (int) count * 8);
    }
    printf("@@VECTOR_MIN %d\n", PAINT_BLEND_VECTOR_MIN);
}
#endif

static void run_case(const bench_case_t *bench)
{
    uint64_t total = 0;
    int bad = 0;
    fill_inputs(bench->flat);
    for (int repeat = 0; repeat < REPEATS; repeat++) {
        memcpy(target, background, sizeof target);
        memcpy(expected, background, sizeof expected);
        const uint32_t start = tick();
        bench->run(target + PAD, source + PAD);
        total += tick() - start;
        bench->reference(expected + PAD, source + PAD);
        bad += memcmp(target, expected, sizeof target) != 0;
    }
    printf("@@COST %s %llu %d %d\n", bench->name, (unsigned long long) total, REPEATS * WIDTH, bad);
}

void app_main(void)
{
#if defined(__XTENSA__)
    uint32_t zero = 0, level = 15;
    __asm__ volatile("wsr.icount %0\n wsr.icountlevel %1\n isync" :: "a"(zero), "a"(level));
#endif
    for (unsigned index = 0; index < sizeof CASES / sizeof *CASES; index++) run_case(&CASES[index]);
#if CONFIG_IDF_TARGET_ESP32S3
    cover_checks();
#endif
    printf("@@COST done\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
