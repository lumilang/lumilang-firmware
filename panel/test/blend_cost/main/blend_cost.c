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
    printf("@@COST done\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
