/* The built-in moves' two mixes, side by side, over every curve, duration and time: the style transition's (a curve at 255,
 * a colour by lv_color_mix, a number by (delta x p) >> 8) and the look engine's (a curve at 1024, a colour by lv_color_mix at
 * p x 255 / 1024, a number by delta x p / 1024). Built and run by tools/mixtable.py. @req UI-166 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "lvgl.h"

enum { CURVES = 7, DURATION_CAP = 2000 };   /* lumilang_curve_t's seven; LUMILANG_EASE_CAP_MS */
static const char *const NAME[CURVES] = { "linear", "ease-in", "ease-out", "ease-in-out", "step-end", "overshoot", "bounce" };
static const int32_t DELTA[] = { 3, 12, 35, 127, 255 };   /* a grow in px, a darken's share, an opacity */
enum { DELTAS = sizeof DELTA / sizeof *DELTA };

static lv_anim_path_cb_t path_of(int curve)
{
    switch (curve) {
    case 1: return lv_anim_path_ease_in;
    case 2: return lv_anim_path_ease_out;
    case 3: return lv_anim_path_ease_in_out;
    case 4: return lv_anim_path_step;
    case 5: return lv_anim_path_overshoot;
    case 6: return lv_anim_path_bounce;
    default: return lv_anim_path_linear;
    }
}

static int32_t at(int curve, int32_t end, int32_t ms, int32_t elapsed)
{
    lv_anim_t a;
    lv_anim_init(&a);
    a.start_value = 0;
    a.end_value = end;
    a.duration = ms;
    a.act_time = elapsed;
    return path_of(curve)(&a);
}

static int32_t clamp(int32_t low, int32_t value, int32_t high) { return value < low ? low : value > high ? high : value; }

typedef struct { int32_t worst, ms, elapsed; uint64_t differ; } worst_t;
static void note(worst_t *w, int32_t gap, int32_t ms, int32_t elapsed)
{
    gap = gap < 0 ? -gap : gap;
    w->differ += gap != 0;
    if (gap > w->worst) *w = (worst_t) { gap, ms, elapsed, w->differ };
}

int main(void)
{
    lv_init();
    uint64_t pairs = 0;
    printf("curve        pairs(ms,t)  level(255)  at ms,t        black-white channel  at ms,t");
    for (int d = 0; d < DELTAS; d++) printf("   number d=%d", (int) DELTA[d]);
    printf("\n");
    for (int curve = 0; curve < CURVES; curve++) {
        worst_t level = { 0 }, channel = { 0 }, number[DELTAS] = { { 0 } };
        uint64_t count = 0;
        for (int32_t ms = 1; ms <= DURATION_CAP; ms++)
            for (int32_t elapsed = 0; elapsed <= ms; elapsed++) {
                int32_t old_p = at(curve, 255, ms, elapsed), new_p = at(curve, 1024, ms, elapsed);
                int32_t new_level = clamp(0, new_p * 255 / 1024, 255), old_level = old_p <= 0 ? 0 : old_p >= 255 ? 255 : old_p;
                note(&level, new_level - old_level, ms, elapsed);
                lv_color_t was = lv_color_mix(lv_color_white(), lv_color_black(), (lv_opa_t) old_level);
                lv_color_t now = lv_color_mix(lv_color_white(), lv_color_black(), (lv_opa_t) new_level);
                note(&channel, (int32_t) (now.red > was.red ? now.red - was.red : was.red - now.red), ms, elapsed);
                for (int d = 0; d < DELTAS; d++) {
                    int32_t old_number = old_p == 0 ? 0 : old_p >= 255 ? DELTA[d] : (DELTA[d] * old_p) >> 8;
                    int32_t new_number = DELTA[d] * new_p / 1024;
                    note(&number[d], new_number - old_number, ms, elapsed);
                }
                count++;
            }
        pairs += count;
        printf("%-12s %11llu  %10d  %5d,%-5d  %19d  %5d,%-5d", NAME[curve], (unsigned long long) count, (int) level.worst, (int) level.ms, (int) level.elapsed,
               (int) channel.worst, (int) channel.ms, (int) channel.elapsed);
        for (int d = 0; d < DELTAS; d++) printf("  %4d@%d,%d", (int) number[d].worst, (int) number[d].ms, (int) number[d].elapsed);
        printf("\n");
        printf("  pairs where the level differs: %llu of %llu (colour); the numbers' counts:", (unsigned long long) level.differ, (unsigned long long) count);
        for (int d = 0; d < DELTAS; d++) printf(" d=%d %llu", (int) DELTA[d], (unsigned long long) number[d].differ);
        printf("\n");
    }
    printf("%llu (curve, duration, time) triples\n", (unsigned long long) pairs);
    return 0;
}
