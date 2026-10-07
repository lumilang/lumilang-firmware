/* esp32s3: LVGL's RGB565 fill, mask and copy loops on the PIE vector unit (lv_blend_pie.h, kernels in
 * lv_blend_pie.S). Heads up to a 16-byte boundary and tails stay scalar, with LVGL's own mix. @req UI-95 */
#include <string.h>
#include "esp_log.h"
#include "lvgl.h"
#include "draw/sw/blend/lv_draw_sw_blend_private.h"
#include "lv_blend_pie.h"

void pie565_fill8(uint16_t *d, uint32_t n8, uint32_t c32);
void pie565_copy8(uint16_t *d, const uint16_t *s, uint32_t n8);
void pie565_mix8(uint16_t *d, uint32_t n8, const uint16_t *k);
void pie565_mask16(uint16_t *d, uint32_t n16, const uint8_t *m, const uint16_t *k);

#define PIE_MIN 16   /* a shorter row stays scalar: its head, tail and call cost what the vectors save */

static int8_t s_on = -1;   /* not checked yet */

/* LVGL's RGB565 mix (LV_COLOR_MIX_16_TO_16_PREPARED) at m = (opa + 4) >> 3. */
static inline uint16_t mix(uint16_t fg, uint16_t bg, uint32_t m)
{
    uint32_t b = LV_COLOR_MIX_16_PREPARE(bg), f = LV_COLOR_MIX_16_PREPARE(fg);
    uint32_t r = ((((f - b) * m) >> 5) + b) & 0x07E0F81Fu;
    return (uint16_t) ((r >> 16) | r);
}

/* Pixels before p's next 16-byte boundary, at most n. */
static inline int32_t head(const uint16_t *p, int32_t n)
{
    int32_t h = (int32_t) ((-(uintptr_t) p & 15) >> 1);
    return h < n ? h : n;
}

static void row_fill(uint16_t *p, int32_t n, uint16_t c)
{
    uint32_t c2 = c | (uint32_t) c << 16, *q;
    if (((uintptr_t) p & 2) && n) {
        *p++ = c;
        n--;
    }
    for (q = (uint32_t *) p; n >= 2 && ((uintptr_t) q & 15); n -= 2) *q++ = c2;
    if (n >= 8) {
        pie565_fill8((uint16_t *) q, (uint32_t) n >> 3, c2);
        q += (n >> 3) * 4;
        n &= 7;
    }
    for (; n >= 2; n -= 2) *q++ = c2;
    if (n) *(uint16_t *) q = c;
}

static void row_copy(uint16_t *d, const uint16_t *s, int32_t n)
{
    int32_t h = head(d, n), i;
    for (i = 0; i < h; i++) d[i] = s[i];
    d += h;
    s += h;
    n -= h;
    if (n >= 8) {
        pie565_copy8(d, s, (uint32_t) n >> 3);
        d += n & ~7;
        s += n & ~7;
        n &= 7;
    }
    for (i = 0; i < n; i++) d[i] = s[i];
}

/* pie565_mix8's table: c at m over any background, per channel (bg * a + fg * m) >> 5 with a = 32 - m. */
static void k_mix(uint16_t *k, uint16_t c, uint32_t m)
{
    uint32_t a = 32 - m, fr = c >> 11, fg = (c >> 5) & 0x3F, fb = c & 0x1F;
    const uint16_t v[12] = { 0xF800, a, 32 * fr * m, 0xFC00, 128, 64 * a, fb * m, 2, 0x07E0, 2 * a, fg * m, 0x1F };
    memcpy(k, v, sizeof v);
}

static void row_mix(uint16_t *p, int32_t n, uint16_t c, uint32_t m, const uint16_t *k)
{
    int32_t h = head(p, n), i;
    for (i = 0; i < h; i++) p[i] = mix(c, p[i], m);
    p += h;
    n -= h;
    if (n >= 8) {
        pie565_mix8(p, (uint32_t) n >> 3, k);
        p += n & ~7;
        n &= 7;
    }
    for (i = 0; i < n; i++) p[i] = mix(c, p[i], m);
}

/* pie565_mask16's table, for c through a mask: m and a come from each mask byte. */
static void k_mask(uint16_t *k, uint16_t c)
{
    uint32_t fr = c >> 11, fg = (c >> 5) & 0x3F, fb = c & 0x1F;
    const uint16_t v[14] = { 4, 8, 32, 0xF800, 2048 * fr, 0xFC00, 128, 0x07E0, 64 * fg, 0x07E0, 0x1F, 4096, 64 * fb, 2 };
    memcpy(k, v, sizeof v);
}

static inline uint16_t mask_px(uint16_t c, uint16_t bg, uint8_t mk)
{
    uint32_t m = (mk + 4u) >> 3;
    return m == 0 ? bg : m == 32 ? c : mix(c, bg, m);
}

static void row_mask(uint16_t *p, int32_t n, uint16_t c, const uint8_t *mk, const uint16_t *k)
{
    int32_t h = head(p, n), i;
    for (i = 0; i < h; i++) p[i] = mask_px(c, p[i], mk[i]);
    p += h;
    mk += h;
    n -= h;
    if (n >= 16) {
        pie565_mask16(p, (uint32_t) n >> 4, mk, k);
        p += n & ~15;
        mk += n & ~15;
        n &= 15;
    }
    for (i = 0; i < n; i++) p[i] = mask_px(c, p[i], mk[i]);
}

/* Every kernel once, at odd alignments, against the scalar mix: QEMU is the only tier that ran them. */
static __attribute__((noinline, cold)) bool check(void)
{
    uint16_t v[2][48] __attribute__((aligned(16)));
    uint8_t mk[48];
    uint16_t k[14];
    uint32_t s = 0x2545F491u, i, bad = 0;
    for (i = 0; i < 48; i++) {
        s = s * 1664525u + 1013904223u;
        v[0][i] = v[1][i] = (uint16_t) (s >> 16);
        mk[i] = (uint8_t) (i & 1 ? s >> 8 : i & 2 ? 255 : 0);
    }
    row_fill(&v[0][1], 33, 0xA5C3);
    for (i = 1; i < 34; i++) v[1][i] = 0xA5C3;
    k_mix(k, 0x1234, 13);
    row_mix(&v[0][3], 40, 0x1234, 13, k);
    for (i = 3; i < 43; i++) v[1][i] = mix(0x1234, v[1][i], 13);
    k_mask(k, 0xF00F);
    row_mask(&v[0][2], 38, 0xF00F, &mk[5], k);
    for (i = 2; i < 40; i++) v[1][i] = mix(0xF00F, v[1][i], (mk[i + 3] + 4u) >> 3);
    row_copy(&v[0][24], &v[0][1], 20);
    for (i = 24; i < 44; i++) v[1][i] = v[1][i - 23];
    for (i = 0; i < 48; i++) bad += v[0][i] != v[1][i];
    if (bad) ESP_LOGW("lv_blend_pie", "the vector blend disagrees with the scalar mix (%u px): scalar loops", (unsigned) bad);
    return !bad;
}

bool lv_blend_pie_ok(void)
{
    if (s_on < 0) s_on = check();
    return s_on > 0;
}

void lv_blend_pie_force(bool on)
{
    s_on = on;
}

int lv_blend_pie_fill(lv_draw_sw_blend_fill_dsc_t *dsc)
{
    int32_t w = dsc->dest_w, h = dsc->dest_h, stride = dsc->dest_stride;
    if (stride == w * 2) {   /* one long row, as LVGL's loop takes it */
        w *= h;
        h = 1;
    }
    if (w < PIE_MIN || !lv_blend_pie_ok()) return LV_RESULT_INVALID;
    uint16_t c = lv_color_to_u16(dsc->color);
    uint8_t *row = dsc->dest_buf;
    for (int32_t y = 0; y < h; y++, row += stride) row_fill((uint16_t *) row, w, c);
    return LV_RESULT_OK;
}

int lv_blend_pie_fill_opa(lv_draw_sw_blend_fill_dsc_t *dsc)
{
    int32_t w = dsc->dest_w, h = dsc->dest_h, stride = dsc->dest_stride;
    if (w < PIE_MIN || !lv_blend_pie_ok()) return LV_RESULT_INVALID;
    uint16_t c = lv_color_to_u16(dsc->color), k[12];
    uint32_t m = (dsc->opa + 4u) >> 3;
    uint8_t *row = dsc->dest_buf;
    if (m == 0) return LV_RESULT_OK;   /* the mix keeps the background */
    if (m == 32) {
        for (int32_t y = 0; y < h; y++, row += stride) row_fill((uint16_t *) row, w, c);
        return LV_RESULT_OK;
    }
    k_mix(k, c, m);
    for (int32_t y = 0; y < h; y++, row += stride) row_mix((uint16_t *) row, w, c, m, k);
    return LV_RESULT_OK;
}

int lv_blend_pie_fill_mask(lv_draw_sw_blend_fill_dsc_t *dsc)
{
    int32_t w = dsc->dest_w, h = dsc->dest_h, stride = dsc->dest_stride;
    if (w < PIE_MIN || !lv_blend_pie_ok()) return LV_RESULT_INVALID;
    uint16_t c = lv_color_to_u16(dsc->color), k[14];
    const uint8_t *mk = dsc->mask_buf;
    uint8_t *row = dsc->dest_buf;
    k_mask(k, c);
    for (int32_t y = 0; y < h; y++, row += stride, mk += dsc->mask_stride) row_mask((uint16_t *) row, w, c, mk, k);
    return LV_RESULT_OK;
}

int lv_blend_pie_copy(lv_draw_sw_blend_image_dsc_t *dsc)
{
    int32_t w = dsc->dest_w, h = dsc->dest_h;
    if (w < PIE_MIN || !lv_blend_pie_ok()) return LV_RESULT_INVALID;
    uint8_t *d = dsc->dest_buf;
    const uint8_t *s = dsc->src_buf;
    for (int32_t y = 0; y < h; y++, d += dsc->dest_stride, s += dsc->src_stride) row_copy((uint16_t *) d, (const uint16_t *) s, w);
    return LV_RESULT_OK;
}

bool lv_blend_pie_row(uint16_t *p, int32_t n, uint16_t c, uint8_t opa)
{
    if (n < PIE_MIN || !lv_blend_pie_ok()) return false;
    uint32_t m = (opa + 4u) >> 3;
    if (opa >= LV_OPA_MAX || m == 32) {
        row_fill(p, n, c);
    } else if (m) {
        uint16_t k[12];
        k_mix(k, c, m);
        row_mix(p, n, c, m, k);
    }
    return true;
}
