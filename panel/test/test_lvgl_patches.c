/* panel/main/patches/lvgl/ on the host LVGL.
 * 0001: a rotated image whose scratch rows the pool cannot hold fails its draw task, the frame
 * still renders, and the image draws again once the pool has room. Unpatched, the same frame dies
 * in LV_ASSERT_MALLOC (abort). @req CAP-1
 * 0007: the circle cache outlives a refresh, and a radius no longer drawn is the one replaced.
 * 0008: a glyph is expanded only in the rows its draw reads. */
#include <stdio.h>
#include <stdlib.h>

#include "lvgl.h"
#include "lvgl_private.h"

#define W 240
#define H 160
#define IMG 100
#define RESERVE 1400 /* room for the frame's draw tasks, less than the ~1.7 KB of scratch rows */

static uint16_t fb[W * H];
static uint16_t pixels[IMG * IMG];
static void *fill[4096];
static int fills;
static int failures;

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void) a;
    (void) px;
    lv_display_flush_ready(d);
}

static uint16_t centre(void)
{
    return fb[(H / 2) * W + W / 2];
}

static void expect(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static void frame(lv_obj_t *scr)
{
    lv_obj_invalidate(scr);
    lv_refr_now(NULL);
}

static bool circle_cached(int32_t r)
{
    for (int i = 0; i < LV_DRAW_SW_CIRCLE_CACHE_SIZE; i++)
        if (LV_GLOBAL_DEFAULT()->sw_circle_cache[i].radius == r && LV_GLOBAL_DEFAULT()->sw_circle_cache[i].buf)
            return true;
    return false;
}

/* One rounded box per radius, 36 px so no radius here is clamped, six to a row. */
static void rounded(lv_obj_t *scr, const int32_t *radii, int n)
{
    lv_obj_clean(scr);
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = lv_obj_create(scr);
        lv_obj_remove_style_all(b);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, radii[i], 0);
        lv_obj_set_size(b, 36, 36);
        lv_obj_set_pos(b, (i % 6) * 40, (i / 6) * 40);
    }
}

static void circle_cache(lv_obj_t *scr)
{
    static const int32_t first[] = { 18 };
    static const int32_t later[] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 };
    int n = LV_DRAW_SW_CIRCLE_CACHE_SIZE < 16 ? LV_DRAW_SW_CIRCLE_CACHE_SIZE : 16;
    rounded(scr, first, 1);
    for (int f = 0; f < 50; f++)   /* unaged, 50 uses of life would outlast every new radius */
        frame(scr);
    expect(circle_cached(18), "a radius drawn last refresh is still cached (0007 keeps the cache)");
    rounded(scr, later, n);
    for (int f = 0; f < 16; f++)
        frame(scr);
    int held = 0;
    for (int i = 0; i < n; i++)
        held += circle_cached(later[i]);
    expect(held == n && !circle_cached(18), "a document's new radii replace a radius no longer drawn (0007 ages it)");
    lv_obj_clean(scr);
}
/* 0008: a glyph expanded for a window of rows writes exactly those rows, each as the whole glyph's. */
extern int32_t lv_font_fmt_txt_rows[2];

static void glyph_rows(void)
{
    const lv_font_t *fonts[] = { &lv_font_montserrat_14, &lv_font_montserrat_48 };
    int bad = 0, glyphs = 0;
    for (unsigned f = 0; f < sizeof fonts / sizeof fonts[0]; f++) {
        for (uint32_t cp = 0x21; cp < 0x7F; cp++) {
            lv_font_glyph_dsc_t g;
            if (!lv_font_get_glyph_dsc(fonts[f], &g, cp, 0) || !g.box_w || !g.box_h) continue;
            lv_draw_buf_t *whole = lv_draw_buf_create(g.box_w, g.box_h, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
            lv_draw_buf_t *part = lv_draw_buf_create(g.box_w, g.box_h, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
            uint32_t stride = whole->header.stride;
            lv_font_get_glyph_bitmap(&g, whole);
            for (int32_t y0 = -2; y0 < g.box_h; y0 += 3) {
                int32_t y1 = y0 + 9;
                lv_memset(part->data, 0xA5, stride * g.box_h);
                lv_font_fmt_txt_rows[0] = y0;
                lv_font_fmt_txt_rows[1] = y1;
                lv_font_get_glyph_bitmap(&g, part);
                lv_font_fmt_txt_rows[0] = 0;
                lv_font_fmt_txt_rows[1] = INT32_MAX;
                for (int32_t y = 0; y < g.box_h; y++) {
                    const uint8_t *a = whole->data + y * stride, *b = part->data + y * stride;
                    bool in = y >= y0 && y <= y1;
                    for (int32_t x = 0; x < g.box_w; x++)
                        bad += in ? a[x] != b[x] : b[x] != 0xA5;
                }
            }
            lv_draw_buf_destroy(whole);
            lv_draw_buf_destroy(part);
            glyphs++;
        }
    }
    printf("glyph rows: %d glyphs, %d wrong bytes\n", glyphs, bad);
    expect(glyphs > 150 && bad == 0, "a glyph's rows in the window match the whole expansion, and no other row is written (0008)");
}

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_buffers(d, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);
    circle_cache(lv_screen_active());
    glyph_rows();

    for (int i = 0; i < IMG * IMG; i++)
        pixels[i] = 0xF800; /* red */
    static lv_image_dsc_t dsc;
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc.header.w = IMG;
    dsc.header.h = IMG;
    dsc.header.stride = IMG * 2;
    dsc.data = (const uint8_t *) pixels;
    dsc.data_size = sizeof pixels;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_t *img = lv_image_create(scr);
    lv_image_set_src(img, &dsc);
    lv_image_set_pivot(img, IMG / 2, IMG / 2);
    lv_image_set_rotation(img, 450);
    lv_obj_center(img);

    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    frame(scr);
    expect(centre() == 0xF800, "with room in the pool the rotated image draws");

    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0000FF), 0);
    void *reserve = lv_malloc(RESERVE);
    for (size_t size = 16384; size >= 8; size /= 2)
        while (fills < (int) (sizeof fill / sizeof fill[0]) && (fill[fills] = lv_malloc(size)))
            fills++;
    lv_free(reserve);
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    printf("pool: %u B free, largest block %u B\n", (unsigned) mon.free_size,
           (unsigned) mon.free_biggest_size);
    frame(scr);
    expect(fb[0] == 0x001F, "a full pool still renders the frame (the background turned blue)");
    expect(centre() == 0x001F, "a full pool fails the image's draw task instead of asserting");

    while (fills)
        lv_free(fill[--fills]);
    frame(scr);
    expect(centre() == 0xF800, "with room again the image draws again");
    return failures ? 1 : 0;
}
