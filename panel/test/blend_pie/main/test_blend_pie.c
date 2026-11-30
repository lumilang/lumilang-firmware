/* Randomised: every PIE hook (lv_blend_pie.h) against LVGL's scalar loop it replaces, the same call with the
 * vectors off, over widths, row strides, buffer and mask alignments, opacities, masks and backgrounds; the whole
 * buffer is compared, so a write outside the area counts too. Also the instructions each takes (QEMU -icount). */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "draw/sw/blend/lv_draw_sw_blend_private.h"
#include "draw/sw/blend/lv_draw_sw_blend_to_rgb565.h"
#include "lv_blend_pie.h"
#include "color_fill_rgb565.h"
#include "../../../../tools/bench_counter.h"

#ifndef PIE_CASES
#define PIE_CASES 400   /* CI; test_blend_pie.py --full builds 6000 */
#endif
#define PX (4 * 520 + 64)

static uint16_t s_bg[PX] __attribute__((aligned(16))), s_a[PX] __attribute__((aligned(16))),
    s_b[PX] __attribute__((aligned(16))), s_src[PX] __attribute__((aligned(16)));
static uint8_t s_mask[PX] __attribute__((aligned(16)));
static uint32_t s_seed = 20261007;

static uint32_t rnd(uint32_t n)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (s_seed >> 8) % n;
}

enum { FILL, OPA, MASK, COPY, ROW, KINDS };
static const char *const NAME[KINDS] = { "fill", "opa", "mask", "copy", "row" };
static uint64_t s_ins[KINDS][2], s_px[KINDS];
static uint32_t s_n[KINDS], s_bad[KINDS];

static lv_color_t color(uint16_t c)
{
    return lv_color_make((c >> 11) << 3, ((c >> 5) & 63) << 2, (c & 31) << 3);
}

static void draw(int kind, uint16_t *buf, bool pie, int32_t x0, int32_t w, int32_t h, int32_t stride, int32_t mo,
                 int32_t ms, int32_t so, int32_t ss, uint16_t c, lv_opa_t opa)
{
    lv_draw_sw_blend_fill_dsc_t f = { .dest_buf = buf + x0, .dest_w = w, .dest_h = h, .dest_stride = stride * 2,
                                      .mask_buf = kind == MASK ? s_mask + mo : NULL, .mask_stride = ms,
                                      .color = color(c), .opa = opa };
    lv_draw_sw_blend_image_dsc_t d = { .dest_buf = buf + x0, .dest_w = w, .dest_h = h, .dest_stride = stride * 2,
                                       .src_buf = s_src + so, .src_stride = ss * 2,
                                       .src_color_format = LV_COLOR_FORMAT_RGB565, .opa = LV_OPA_COVER,
                                       .blend_mode = LV_BLEND_MODE_NORMAL };
    lv_blend_pie_force(pie);
    uint32_t start = region_open();
    if (kind == COPY) lv_draw_sw_blend_image_to_rgb565(&d);
    else if (kind != ROW || !pie || !lv_blend_pie_on() || !lv_blend_pie_rows(buf + x0, w, 1, 0, c, opa)) lv_draw_sw_blend_color_to_rgb565(&f);
    s_ins[kind][pie] += region_close(start, "PIE", NAME[kind]);
}

static const lv_opa_t EDGE[] = { 0, 1, 2, 3, 4, 5, 11, 12, 13, 124, 127, 128, 250, 251, 252 };

static lv_opa_t pick_opa(int kind)
{
    if (kind == FILL || kind == COPY) return LV_OPA_COVER;
    if (kind == MASK) return rnd(2) ? LV_OPA_COVER : LV_OPA_MAX;
    if (kind == ROW && rnd(3) == 0) return (lv_opa_t) (LV_OPA_MAX + rnd(3));
    return rnd(3) ? (lv_opa_t) rnd(LV_OPA_MAX) : EDGE[rnd(sizeof EDGE)];
}

static uint8_t mask_byte(int mk, int32_t i)
{
    switch (mk) {
    case 0: return (uint8_t) rnd(256);                   /* noise */
    case 1: return (i / 11) & 1 ? 255 : 0;               /* runs */
    case 2: return (uint8_t) (i * 5);                     /* a ramp */
    default: return (uint8_t) (rnd(8) ? (rnd(2) ? 255 : 0) : rnd(256));   /* mostly whole, some edges */
    }
}

/* The first `used` pixels; past them the buffers keep the last case's, compared whole all the same. */
static void inputs(int32_t used)
{
    int bgk = (int) rnd(3), mk = (int) rnd(4);
    uint16_t flat = (uint16_t) rnd(65536);
    for (int32_t i = 0; i < used; i++) {
        s_bg[i] = bgk == 0 ? (uint16_t) rnd(65536) : bgk == 1 ? flat : (uint16_t) (flat + (i / 7));
        s_src[i] = (uint16_t) rnd(65536);
        s_mask[i] = mask_byte(mk, i);
    }
}

/* kind < 0: all random; else a sweep case of that kind, width and alignment (opa < 0: random). */
static void one(int kind, int32_t w, int32_t x0, int opa_pick)
{
    if (kind < 0) {
        kind = (int) rnd(KINDS);
        w = 1 + (int32_t) rnd(rnd(4) ? 80 : 480);
        x0 = (int32_t) rnd(16);
    }
    int32_t h = kind == ROW ? 1 : 1 + (int32_t) rnd(3), stride = w + (int32_t) (rnd(5) ? rnd(9) : 0);
    int32_t mo = (int32_t) rnd(16), ms = w + (int32_t) rnd(7), so = (int32_t) rnd(16), ss = w + (int32_t) rnd(9);
    uint16_t c = (uint16_t) rnd(65536);
    lv_opa_t opa = opa_pick >= 0 && kind != FILL && kind != COPY && kind != MASK ? (lv_opa_t) opa_pick : pick_opa(kind);
    inputs((h - 1) * (w + 8) + w + 32);
    memcpy(s_a, s_bg, sizeof s_bg);
    memcpy(s_b, s_bg, sizeof s_bg);
    draw(kind, s_a, true, x0, w, h, stride, mo, ms, so, ss, c, opa);
    draw(kind, s_b, false, x0, w, h, stride, mo, ms, so, ss, c, opa);
    s_n[kind]++;
    s_px[kind] += (uint64_t) w * h;
    if (!memcmp(s_a, s_b, sizeof s_a)) return;
    int32_t i = 0;
    while (s_a[i] == s_b[i]) i++;
    if (s_bad[kind]++ < 5)
        printf("@@PIE bad %s w %ld h %ld x0 %ld stride %ld mo %ld so %ld c %04x opa %u: px %ld %04x vs %04x\n", NAME[kind],
               (long) w, (long) h, (long) x0, (long) stride, (long) mo, (long) so, c, opa, (long) i, s_a[i], s_b[i]);
}

void app_main(void)
{
    printf("@@PIE selfcheck %s\n", lv_blend_pie_ok() ? "ok" : "FAILED");
    /* Every kind at every tail (1..17 px) and each side of the 8/16/32/64 px kernel steps, at all 16 alignments
     * and every edge opacity; then random cases from the fixed seed up to PIE_CASES. */
    static const int16_t W[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 23, 24, 25, 31, 32, 33,
                                 47, 48, 49, 63, 64, 65, 79, 80, 81, 127, 128, 129, 479, 480 };
    int n = 0;
    for (int k = 0; k < KINDS; k++)
        for (int i = 0; i < (int) (sizeof W / sizeof W[0]); i++, n++)
            one(k, W[i], (i * 7 + k * 3) % 16, EDGE[(i + k) % (int) sizeof EDGE]);
    for (; n < PIE_CASES; n++) one(-1, 0, 0, -1);
    /* An empty area reaches the vector hook before color_fill_rgb565()'s empty test: lv_blend_pie_rows() bounds its rows. */
    uint32_t bad = 0;
    for (int empty = 0; empty < 4; empty++) {
        for (int pixel = 0; pixel < PX; pixel++) s_a[pixel] = 0xA5A5;
        lv_blend_pie_force(true);
        color_fill_rgb565(s_a + 8, 32, -(empty & 1), 128, 0x1234, empty & 2 ? LV_OPA_COVER : LV_OPA_50, false, true);
        for (int pixel = 0; pixel < PX; pixel++) bad += s_a[pixel] != 0xA5A5;
    }
    printf("@@PIE empty areas wrote %lu pixels\n", (unsigned long) bad);
    for (int k = 0; k < KINDS; k++) {
        bad += s_bad[k];
        printf("@@PIE %s cases %lu bad %lu px %llu instr pie %llu scalar %llu\n", NAME[k], (unsigned long) s_n[k],
               (unsigned long) s_bad[k], (unsigned long long) s_px[k], (unsigned long long) s_ins[k][1],
               (unsigned long long) s_ins[k][0]);
    }
    printf("@@PIE done bad %lu\n", (unsigned long) bad);
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
