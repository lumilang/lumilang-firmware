/* panel/main/patches/lvgl/ on the host LVGL: 0001 (CAP-1) a rotated image the pool cannot hold scratch rows for fails its task; 0007
 * the circle cache; 0008 glyph rows; 0017 (UI-95) masked opacity fills; 0030 scaled A8 rows; 0031 (UI-171) each guard cuts what it
 * names; 0037, built with TEST_LVGL_UNREAD, each unread arm traps and the engine refuses the pictures that reach one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lvgl.h"
#include "lvgl_private.h"

#if !defined(TEST_LVGL_UNREAD)
#include "color_fill_rgb565.h"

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

void lv_draw_sw_mask_age(void);   /* patch 0007, no header */

/* One frame's radius masks, made and freed as a rounded box's draw does, then aged as the port's frame ages them. */
static void radii_drawn(const int32_t *radii, int n)
{
    for (int i = 0; i < n; i++) {
        lv_area_t box = { 0, 0, 35, 35 };
        lv_draw_sw_mask_radius_param_t mask;
        lv_draw_sw_mask_radius_init(&mask, &box, radii[i], false);
        lv_draw_sw_mask_free_param(&mask);
    }
    lv_draw_sw_mask_age();
}

static void circle_cache(void)
{
    static const int32_t first[] = { 18 };
    static const int32_t later[] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 };
    int n = LV_DRAW_SW_CIRCLE_CACHE_SIZE < 16 ? LV_DRAW_SW_CIRCLE_CACHE_SIZE : 16;
    for (int f = 0; f < 50; f++)   /* unaged, 50 uses of life would outlast every new radius */
        radii_drawn(first, 1);
    expect(circle_cached(18), "a radius drawn last frame is still cached (0007 keeps the cache)");
    for (int f = 0; f < 16; f++)
        radii_drawn(later, n);
    int held = 0;
    for (int i = 0; i < n; i++)
        held += circle_cached(later[i]);
    expect(held == n && !circle_cached(18), "a document's new radii replace a radius no longer drawn (0007 ages it)");
}
/* 0007 (CAP-1): a circle the pool cannot hold fails its mask and not the panel. With the pool full, a radius mask is
 * refused (no LVGL assert), its corner row covers nothing so the draw is skipped, and the cache keeps no radius it did
 * not compute; with room again the same mask is computed and cached. */
static void mask_short_pool(void)
{
    enum { R = 100 };
    static void *held[4096];
    int count = 0;
    for (size_t size = 16384; size >= 8; size /= 2)
        while (count < (int) (sizeof held / sizeof held[0]) && (held[count] = lv_malloc(size)))
            count++;
    lv_area_t rect = { 0, 0, 2 * R - 1, 2 * R - 1 };
    lv_draw_sw_mask_radius_param_t param;
    lv_result_t made = lv_draw_sw_mask_radius_init(&param, &rect, R, false);
    static lv_opa_t row[2 * R];
    memset(row, LV_OPA_COVER, sizeof row);
    void *masks[2] = { &param, NULL };
    lv_draw_sw_mask_res_t corner = lv_draw_sw_mask_apply(masks, row, 0, 0, 2 * R);
    lv_draw_sw_mask_free_param(&param);
    while (count)
        lv_free(held[--count]);
    expect(made == LV_RESULT_INVALID && corner == LV_DRAW_SW_MASK_RES_TRANSP && !circle_cached(R),
           "a full pool refuses a circle mask without an assert, and its row covers nothing (0007)");
    made = lv_draw_sw_mask_radius_init(&param, &rect, R, false);
    memset(row, LV_OPA_COVER, sizeof row);
    corner = lv_draw_sw_mask_apply(masks, row, 0, 0, 2 * R);
    bool cached = circle_cached(R);
    lv_draw_sw_mask_free_param(&param);
    expect(made == LV_RESULT_OK && corner == LV_DRAW_SW_MASK_RES_CHANGED && cached && row[0] == 0 && row[R] == LV_OPA_COVER,
           "with room again the same circle is computed, cached and masks its corner (0007)");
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

/* 0017 (@req UI-95): random masks with runs of zeros, at every mask alignment, widths 1-37, 1-3 rows and opacities
 * 1-252, filled through the word-skipping loop to the pixels of the same fill done one pixel a call. */
static void masked_opacity_fill(lv_draw_sw_blend_fill_dsc_t *fill_descriptor, uint16_t *destination,
                                const lv_opa_t *mask, int width, int rows, int stride)
{
    fill_descriptor->dest_buf = destination;
    fill_descriptor->dest_w = width;
    fill_descriptor->dest_h = rows;
    fill_descriptor->dest_stride = stride * 2;
    fill_descriptor->mask_buf = mask;
    fill_descriptor->mask_stride = stride;
    lv_draw_sw_blend_color_to_rgb565(fill_descriptor);
}

static void masked_opacity_words(void)
{
    enum { STRIDE = 48, ROWS = 3 };
    static lv_opa_t mask[STRIDE * ROWS + 4];
    static uint16_t words[STRIDE * ROWS], pixels_one[STRIDE * ROWS];
    int differ = 0, cases = 0;
    srand(17);
    for (int trial = 0; trial < 4000; trial++) {
        int offset = trial % 4, width = 1 + rand() % 37, rows = 1 + rand() % ROWS;
        for (int at = 0; at < STRIDE * ROWS; at++) {
            int pick = rand() % 8;
            mask[offset + at] = pick < 5 ? 0 : pick == 5 ? 255 : (lv_opa_t) (rand() % 256);
            words[at] = pixels_one[at] = (uint16_t) rand();
        }
        lv_draw_sw_blend_fill_dsc_t fill_descriptor = { 0 };
        fill_descriptor.color = lv_color_make(rand() % 256, rand() % 256, rand() % 256);
        fill_descriptor.opa = (lv_opa_t) (1 + rand() % 252);
        masked_opacity_fill(&fill_descriptor, words, mask + offset, width, rows, STRIDE);
        for (int row = 0; row < rows; row++)
            for (int column = 0; column < width; column++)
                masked_opacity_fill(&fill_descriptor, &pixels_one[row * STRIDE + column],
                                    &mask[offset + row * STRIDE + column], 1, 1, STRIDE);
        differ += memcmp(words, pixels_one, sizeof words) != 0;
        cases++;
    }
    printf("      %d of %d masked fills at an opacity differ\n", differ, cases);
    expect(differ == 0,
           "a masked fill at an opacity draws, four mask bytes at a time, the pixels one pixel a call draws (0017)");
}

/* 0033 (@req UI-95): LVGL's colour fill of both byte orders, which LumiLang's spans compile too, against the integer formula
 * written out a pixel at a time: random areas, strides, alignments, opacities and backgrounds (flat, runs, noise). */
static uint16_t colour_fill_pixel(uint16_t colour, uint16_t ground, lv_opa_t opacity)
{
    if (opacity >= LV_OPA_MAX) return colour;
    uint32_t weight = ((uint32_t) opacity + 4) >> 3;
    uint32_t spread = ((uint32_t) colour | (uint32_t) colour << 16) & 0x07E0F81Fu;
    uint32_t under = ((uint32_t) ground | (uint32_t) ground << 16) & 0x07E0F81Fu;
    uint32_t mixed = ((((spread - under) * weight) >> 5) + under) & 0x07E0F81Fu;
    return (uint16_t) ((mixed >> 16) | mixed);
}

enum { COLOUR_FILL_STRIDE = 80, COLOUR_FILL_ROWS = 4 };
static uint16_t colour_drawn[COLOUR_FILL_STRIDE * COLOUR_FILL_ROWS + 8], colour_wanted[COLOUR_FILL_STRIDE * COLOUR_FILL_ROWS + 8];

/* The formula, written out a pixel at a time over the same area. */
static void colour_fill_expected(int offset, int width, int rows, int stride, lv_color_t colour, lv_opa_t opacity, int swapped)
{
    for (int row = 0; row < rows; row++)
        for (int column = 0; column < width; column++) {
            uint16_t *pixel = &colour_wanted[offset + row * stride + column];
            uint16_t result = colour_fill_pixel(lv_color_to_u16(colour), swapped ? lv_color_swap_16(*pixel) : *pixel, opacity);
            *pixel = swapped ? lv_color_swap_16(result) : result;
        }
}

/* One random case: whether LVGL's fill and the formula differ anywhere in the buffer. */
static int colour_fill_trial(int swapped)
{
    int offset = rand() % 4, width = 1 + rand() % (rand() % 4 ? 12 : 70), rows = 1 + rand() % COLOUR_FILL_ROWS;
    int stride = rand() % 3 ? COLOUR_FILL_STRIDE : width;   /* back to back rows too: one long run */
    uint16_t flat = (uint16_t) rand();
    int ground = rand() % 3;
    for (int at = 0; at < COLOUR_FILL_STRIDE * COLOUR_FILL_ROWS + 8; at++)
        colour_drawn[at] = colour_wanted[at] = ground == 0 ? (uint16_t) rand() : ground == 1 ? flat : (uint16_t) (flat + at / 5);
    int pick = rand() % 6;
    lv_opa_t opacity = pick == 0 ? 255 : pick == 1 ? (lv_opa_t) (LV_OPA_MAX - 2 + rand() % 4) : (lv_opa_t) (LV_OPA_MIN + 1 + rand() % 250);
    lv_color_t colour = lv_color_make(rand() % 256, rand() % 256, rand() % 256);
    lv_draw_sw_blend_fill_dsc_t fill_descriptor = { .dest_buf = colour_drawn + offset, .dest_w = width, .dest_h = rows,
                                                    .dest_stride = stride * 2, .color = colour, .opa = opacity };
    if (swapped) lv_draw_sw_blend_color_to_rgb565_swapped(&fill_descriptor);
    else lv_draw_sw_blend_color_to_rgb565(&fill_descriptor);
    colour_fill_expected(offset, width, rows, stride, colour, opacity, swapped);
    return memcmp(colour_drawn, colour_wanted, sizeof colour_drawn) != 0;
}

/* An empty area (width or height 0 or less) or an empty span (width 0 or less) writes no pixel, in either byte order,
 * at any opacity: the fill bounds its own rows and columns rather than trusting its callers. */
static void colour_fill_empty(void)
{
    static const int32_t sizes[][2] = { { 0, 3 }, { -1, 3 }, { -2, 3 }, { 5, 0 }, { 5, -1 }, { 0, 0 } };
    int written = 0;
    for (unsigned size = 0; size < sizeof sizes / sizeof sizes[0]; size++)
        for (int variant = 0; variant < 8; variant++) {
            uint16_t pixels[64];
            bool area = (variant & 4) != 0;   /* a span (LumiLang's) is one row by construction: only its width varies */
            if (!area && sizes[size][0] > 0) continue;
            for (int index = 0; index < 64; index++) pixels[index] = 0xA5A5;
            color_fill_rgb565(pixels + 5, sizes[size][0], area ? sizes[size][1] : 1, 32, 0x1234, variant & 1 ? LV_OPA_COVER : LV_OPA_50,
                              (variant & 2) != 0, area);
            for (int index = 0; index < 64; index++) written += pixels[index] != 0xA5A5;
        }
    printf("      an empty colour fill wrote %d pixels\n", written);
    expect(written == 0, "an empty area or span writes no pixel, both byte orders, both callers (0033)");
}

static void colour_fill_exact(void)
{
    for (int swapped = 0; swapped < 2; swapped++) {
        int differ = 0, cases = 20000;
        srand(33 + swapped);
        for (int trial = 0; trial < cases; trial++) differ += colour_fill_trial(swapped);
        printf("      %d of %d %s colour fills differ from the formula\n", differ, cases, swapped ? "byte-swapped" : "RGB565");
        expect(differ == 0, swapped ? "a byte-swapped RGB565 colour fill is the integer formula, every pixel (0033)"
                                    : "an RGB565 colour fill is the integer formula, every pixel (0033)");
    }
}

/* The general transform's pixel of an A8 picture at source point (xu, yu) in 256ths: its four taps, 0 past the picture. */
static uint8_t four_taps(const uint8_t *src, int32_t w, int32_t h, int32_t stride, int32_t xu, int32_t yu)
{
    if (xu >> 8 < 0 || xu >> 8 >= w || yu >> 8 < 0 || yu >> 8 >= h) return 0;
    int32_t xo = xu - 0x80, yo = yu - 0x80;
    uint32_t a[4];
    for (int i = 0; i < 4; i++) {
        int32_t sx = (xo >> 8) + (i & 1), sy = (yo >> 8) + (i >> 1);
        a[i] = sx >= 0 && sx < w && sy >= 0 && sy < h ? src[sy * stride + sx] : 0;
    }
    uint32_t fx = (uint32_t) xo & 0xFF, fy = (uint32_t) yo & 0xFF;
    uint32_t top = a[0] * (256 - fx) + a[1] * fx, bottom = a[2] * (256 - fx) + a[3] * fx;
    return (uint8_t) ((top * (256 - fy) + bottom * fy) >> 16);
}

/* 0030: random A8 pictures of 1-140 px, scaled 1/32-12x on each axis about a corner or a point inside, their rows
 * drawn from left of the picture to past it, against the four taps at each pixel's source point as the unturned
 * transform finds it (the steps 16384 x 1024 / scale, clamped to the last row and column). */
static void scaled_a8_rows(void)
{
    enum { SIDE = 140, WIDE = 600, ROWS = 40 };
    static uint8_t source[SIDE * (SIDE + 4)], drawn[WIDE * ROWS];
    int differ = 0, cases = 0;
    srand(29);
    for (int trial = 0; trial < 3000; trial++) {
        int32_t w = 1 + rand() % SIDE, h = 1 + rand() % SIDE, stride = w + rand() % 4;
        for (int at = 0; at < stride * h; at++)
            source[at] = (uint8_t) (rand() % 4 ? rand() % 256 : 255 * (rand() % 2));
        lv_draw_image_dsc_t image;
        lv_draw_image_dsc_init(&image);
        image.scale_x = 8 + rand() % 2993;
        image.scale_y = trial % 5 ? 8 + rand() % 2993 : image.scale_x;
        image.pivot.x = rand() % 4 ? 0 : rand() % w - 2;
        image.pivot.y = rand() % 4 ? 0 : rand() % h - 2;
        image.antialias = 1;
        int32_t width = 1 + rand() % WIDE, rows = 1 + rand() % ROWS;
        int32_t left = rand() % (w * image.scale_x / 256 + 40) - 20, top = rand() % (h * image.scale_y / 256 + 40) - 20;
        lv_area_t area = { left, top, left + width - 1, top + rows - 1 };
        lv_draw_sw_transform(&area, source, w, h, stride, &image, NULL, LV_COLOR_FORMAT_A8, drawn);
        int32_t step_x = 16777216 / image.scale_x, step_y = 16777216 / image.scale_y;
        int32_t x_from = -image.pivot.x * 65536 / image.scale_x + image.pivot.x * 256 + 0x80;
        int32_t y_from = -image.pivot.y * 65536 / image.scale_y + image.pivot.y * 256 + 0x80;
        int bad = 0;
        for (int32_t y = 0; y < rows; y++) {
            int32_t yu = y_from + ((step_y * (top + y)) >> 8);
            if (yu > (h - 1) * 256 + 0x80) yu = (h - 1) * 256 + 0x80;
            for (int32_t x = 0; x < width; x++) {
                int32_t xu = x_from + ((step_x * (left + x)) >> 8);
                if (xu > (w - 1) * 256 + 0x80) xu = (w - 1) * 256 + 0x80;
                bad |= drawn[y * width + x] != four_taps(source, w, h, stride, xu, yu);
            }
        }
        differ += bad;
        cases++;
    }
    printf("      %d of %d scaled A8 pictures differ\n", differ, cases);
    expect(differ == 0, "a scaled, unturned A8 picture's rows draw the four-tap pixels (0030)");
}

#if LUMILANG_PIXEL_METER
/* 0020 (MEA-8): each blend call adds its area and one call to the slots of its kind, and only that. The slots are lumilang_debug.h's
 * lumilang_pixel_kind_t, which the engine reads and zeroes each refresh. */
extern uint64_t lv_pixel_meter_px[8], lv_pixel_meter_calls[8];
extern uint8_t lv_pixel_meter_hint;
enum { PM_FLAT, PM_BLEND, PM_MASKED, PM_KERNEL, PM_POLY, PM_IMAGE, PM_TEXT, PM_OTHER };

static void pixel_meter_frame(lv_obj_t *screen)
{
    memset(lv_pixel_meter_px, 0, sizeof lv_pixel_meter_px);
    memset(lv_pixel_meter_calls, 0, sizeof lv_pixel_meter_calls);
    frame(screen);
}

static void pixel_meter_box(lv_obj_t *screen, lv_opa_t opacity, int32_t radius)
{
    lv_obj_t *box = lv_obj_create(screen);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, 20, 10);
    lv_obj_set_size(box, 100, 50);
    lv_obj_set_style_bg_color(box, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_bg_opa(box, opacity, 0);
    lv_obj_set_style_radius(box, radius, 0);
}

static void pixel_meter(lv_obj_t *screen)
{
    lv_obj_clean(screen);
    lv_obj_set_style_bg_color(screen, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    pixel_meter_frame(screen);
    uint64_t page = lv_pixel_meter_px[PM_FLAT], page_calls = lv_pixel_meter_calls[PM_FLAT];
    expect(page == W * H && page_calls == 1, "a blank page is one flat call of its W x H pixels");
    pixel_meter_box(screen, LV_OPA_COVER, 0);
    pixel_meter_frame(screen);
    expect(lv_pixel_meter_px[PM_FLAT] == page + 5000 && lv_pixel_meter_calls[PM_FLAT] == page_calls + 1, "an opaque 100x50 box adds 5,000 flat pixels in one call");
    pixel_meter_box(screen, LV_OPA_COVER, 0);
    pixel_meter_frame(screen);
    expect(lv_pixel_meter_px[PM_FLAT] == page + 10000 && lv_pixel_meter_calls[PM_FLAT] == page_calls + 2, "a second box over it adds 5,000 more: the covered pixels count twice");
    lv_obj_clean(screen);
    pixel_meter_box(screen, LV_OPA_50, 0);
    pixel_meter_frame(screen);
    expect(lv_pixel_meter_px[PM_BLEND] == 5000 && lv_pixel_meter_calls[PM_BLEND] == 1 && lv_pixel_meter_px[PM_FLAT] == page, "a translucent box is 5,000 blend pixels, no flat ones");
    lv_obj_clean(screen);
    pixel_meter_box(screen, LV_OPA_COVER, 12);
    pixel_meter_frame(screen);
    expect(lv_pixel_meter_px[PM_FLAT] + lv_pixel_meter_px[PM_MASKED] == page + 5000 && lv_pixel_meter_px[PM_MASKED] > 0,
           "a rounded box is its 5,000 pixels, those of its corner rows masked");
    lv_obj_clean(screen);
    pixel_meter_box(screen, LV_OPA_COVER, 0);
    lv_pixel_meter_hint = PM_KERNEL + 1;   /* a caller naming its blends: the draw below is counted as the kernel's */
    pixel_meter_frame(screen);
    lv_pixel_meter_hint = 0;
    expect(lv_pixel_meter_px[PM_KERNEL] == page + 5000 && lv_pixel_meter_px[PM_FLAT] == 0, "a hint files every blend under its kind");
    lv_obj_clean(screen);
}
#endif

/* What no task kind of its own names (patch 0031): a gradient, a blend mode, a blend into a premultiplied or an A8 layer, a picture recoloured;
 * and a rectangle's drop shadow and background image (patch 0036). */
enum { GUARD_GRADIENT = 1000, GUARD_DROP_SHADOW, GUARD_BACKGROUND_IMAGE, GUARD_BLEND_MODE, GUARD_PREMUL_LAYER, GUARD_A8_LAYER, GUARD_RECOLOR };

/* The task kinds this build's LUMILANG_LV_NO_ flags cut (patch 0031). */
static const int guards_cut[] = {
#if defined(LUMILANG_LV_NO_GRADIENT) && LUMILANG_LV_NO_GRADIENT
    GUARD_GRADIENT,
#endif
#if defined(LUMILANG_LV_NO_BLEND_MODES) && LUMILANG_LV_NO_BLEND_MODES
    GUARD_BLEND_MODE,
#endif
#if defined(LUMILANG_LV_NO_PREMUL_DEST) && LUMILANG_LV_NO_PREMUL_DEST
    GUARD_PREMUL_LAYER,
#endif
#if defined(LUMILANG_LV_NO_A8_DEST) && LUMILANG_LV_NO_A8_DEST
    GUARD_A8_LAYER,
#endif
#if defined(LUMILANG_LV_NO_RECOLOR) && LUMILANG_LV_NO_RECOLOR
    GUARD_RECOLOR,
#endif
#if defined(LUMILANG_LV_NO_SHADOW) && LUMILANG_LV_NO_SHADOW
    LV_DRAW_TASK_TYPE_BOX_SHADOW,
#endif
#if defined(LUMILANG_LV_NO_BLUR) && LUMILANG_LV_NO_BLUR
    LV_DRAW_TASK_TYPE_BLUR,
    GUARD_DROP_SHADOW,
#endif
#if defined(LUMILANG_LV_NO_OBJECTS) && LUMILANG_LV_NO_OBJECTS
    GUARD_BACKGROUND_IMAGE,
#endif
#if defined(LUMILANG_LV_NO_TRIANGLE) && LUMILANG_LV_NO_TRIANGLE
    LV_DRAW_TASK_TYPE_TRIANGLE,
#endif
#if defined(LUMILANG_LV_NO_LINE) && LUMILANG_LV_NO_LINE
    LV_DRAW_TASK_TYPE_LINE,
#endif
#if defined(LUMILANG_LV_NO_ARC) && LUMILANG_LV_NO_ARC
    LV_DRAW_TASK_TYPE_ARC,
#endif
    -1
};

static bool guard_cuts(lv_draw_task_type_t kind)
{
    for (const int *cut = guards_cut; *cut >= 0; cut++)
        if (*cut == (int) kind) return true;
    return false;
}

static lv_draw_task_type_t guarded_kind;
static bool guarded_queued;

/* An 8 by 8 black picture for the guarded cases that draw one. */
static uint16_t guard_black[8 * 8];
static lv_image_dsc_t guard_picture = { .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 8, .h = 8, .stride = 16 },
                                        .data_size = sizeof guard_black, .data = (const uint8_t *) guard_black };

/* 0036: a rectangle with a drop shadow or a background image, when guarded_kind is one of them; whether it was. */
static bool guarded_rectangle(lv_layer_t *layer, lv_draw_rect_dsc_t *rectangle, const lv_area_t *box)
{
    if ((int) guarded_kind == GUARD_DROP_SHADOW) {
        rectangle->base.drop_shadow_opa = LV_OPA_COVER;
        rectangle->base.drop_shadow_ofs_x = 8;
    } else if ((int) guarded_kind == GUARD_BACKGROUND_IMAGE) {
        rectangle->bg_opa = LV_OPA_TRANSP;
        rectangle->bg_image_src = &guard_picture;
        rectangle->bg_image_opa = LV_OPA_COVER;
    } else return false;
    lv_draw_rect(layer, rectangle, box);
    return true;
}

/* The screen's draw event: a black edge under a blur, then, once queued, one task of guarded_kind over it. */
static void guarded_draw(lv_event_t *event)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t box = { 60, 40, 140, 120 }, half = { 60, 40, 100, 120 };
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = lv_color_black();
    if (guarded_kind == LV_DRAW_TASK_TYPE_BLUR) lv_draw_rect(layer, &rect, &half);
    if (!guarded_queued) return;
    if (guarded_kind == LV_DRAW_TASK_TYPE_BOX_SHADOW) {
        rect.bg_opa = LV_OPA_TRANSP;
        rect.shadow_width = 16;
        lv_draw_rect(layer, &rect, &box);
    } else if (guarded_kind == LV_DRAW_TASK_TYPE_BLUR) {
        lv_draw_blur_dsc_t blur;
        lv_draw_blur_dsc_init(&blur);
        blur.blur_radius = 8;
        lv_draw_blur(layer, &blur, &box);
    } else if (guarded_kind == LV_DRAW_TASK_TYPE_TRIANGLE) {
        lv_draw_triangle_dsc_t triangle;
        lv_draw_triangle_dsc_init(&triangle);
        triangle.p[0] = (lv_point_precise_t) { 60, 120 };
        triangle.p[1] = (lv_point_precise_t) { 100, 40 };
        triangle.p[2] = (lv_point_precise_t) { 140, 120 };
        triangle.color = lv_color_black();
        lv_draw_triangle(layer, &triangle);
    } else if (guarded_kind == LV_DRAW_TASK_TYPE_ARC) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = (lv_point_t) { 100, 80 };
        arc.radius = 40;
        arc.width = 8;
        arc.start_angle = 0;
        arc.end_angle = 270;
        arc.color = lv_color_black();
        lv_draw_arc(layer, &arc);
    } else if ((int) guarded_kind == GUARD_GRADIENT) {
        rect.bg_grad.dir = LV_GRAD_DIR_HOR;
        lv_draw_rect(layer, &rect, &box);
    } else if (guarded_rectangle(layer, &rect, &box)) {
    } else if ((int) guarded_kind == GUARD_RECOLOR) {
        lv_draw_image_dsc_t image;
        lv_draw_image_dsc_init(&image);
        image.src = &guard_picture;
        image.recolor = lv_color_make(255, 0, 0);
        image.recolor_opa = LV_OPA_COVER;
        lv_draw_image(layer, &image, &box);
    } else if ((int) guarded_kind >= GUARD_BLEND_MODE) {   /* a layer of the kind's format, a rect in it, then the layer onto the screen */
        lv_color_format_t format = (int) guarded_kind == GUARD_PREMUL_LAYER ? LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED
                                 : (int) guarded_kind == GUARD_A8_LAYER ? LV_COLOR_FORMAT_A8 : LV_COLOR_FORMAT_ARGB8888;
        lv_layer_t *own = lv_draw_layer_create(layer, format, &box);
        lv_draw_rect(own, &rect, &box);
        lv_draw_image_dsc_t blit;
        lv_draw_image_dsc_init(&blit);
        blit.src = own;
        blit.recolor = lv_color_black();   /* an A8 layer is a mask: this is its colour */
        if ((int) guarded_kind == GUARD_BLEND_MODE) blit.blend_mode = LV_BLEND_MODE_MULTIPLY;
        lv_draw_layer(layer, &blit, &box);
    } else {
        lv_draw_line_dsc_t line;
        lv_draw_line_dsc_init(&line);
        line.p1 = (lv_point_precise_t) { 60, 40 };
        line.p2 = (lv_point_precise_t) { 140, 120 };
        line.width = 4;
        line.color = lv_color_black();
        lv_draw_line(layer, &line);
    }
}

/* In a child, since the trap aborts: exit 0 when the task changed the frame, 3 when it did not. */
static void guarded_child(lv_draw_task_type_t kind)
{
    if (!freopen("/dev/null", "w", stderr)) _exit(4);   /* the trap's report is the expected outcome, not noise */
    static uint16_t without[W * H];
    lv_obj_t *screen = lv_screen_active();
    guarded_kind = kind;
    lv_obj_set_style_bg_color(screen, lv_color_white(), 0);
    lv_obj_add_event_cb(screen, guarded_draw, LV_EVENT_DRAW_MAIN_END, NULL);
    frame(screen);
    memcpy(without, fb, sizeof fb);
    guarded_queued = true;
    frame(screen);
    _exit(memcmp(without, fb, sizeof fb) ? 0 : 3);
}

/* 0031: each task kind, blend mode and layer format the panel's guards cut, drawn once with its flag as this build has it. */
static void guarded_kinds(void)
{
    static const struct { lv_draw_task_type_t kind; const char *name; } kinds[] = {
        { LV_DRAW_TASK_TYPE_BOX_SHADOW, "a box shadow" },
        { LV_DRAW_TASK_TYPE_BLUR, "a blur" },
        { LV_DRAW_TASK_TYPE_TRIANGLE, "a triangle" },
        { LV_DRAW_TASK_TYPE_LINE, "a line" },
        { LV_DRAW_TASK_TYPE_ARC, "an arc" },
        { (lv_draw_task_type_t) GUARD_GRADIENT, "a gradient" },
        { (lv_draw_task_type_t) GUARD_DROP_SHADOW, "a drop shadow" },
        { (lv_draw_task_type_t) GUARD_BACKGROUND_IMAGE, "a rectangle's background image" },
        { (lv_draw_task_type_t) GUARD_BLEND_MODE, "a blend mode" },
        { (lv_draw_task_type_t) GUARD_PREMUL_LAYER, "a premultiplied layer" },
        { (lv_draw_task_type_t) GUARD_A8_LAYER, "an A8 layer" },
        { (lv_draw_task_type_t) GUARD_RECOLOR, "a recoloured picture" },
    };
    for (size_t index = 0; index < sizeof kinds / sizeof kinds[0]; index++) {
        fflush(stdout);
        pid_t child = fork();
        if (child == 0) guarded_child(kinds[index].kind);
        int status = 0;
        bool ended = child > 0 && waitpid(child, &status, 0) == child;
        bool trapped = ended && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
        bool drew = ended && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        bool cut = guard_cuts(kinds[index].kind);
        char what[96];
        snprintf(what, sizeof what, "%s %s (0031, 0036)", kinds[index].name,
                 cut ? "asserts under the trap with its flag set" : "draws with its flag unset");
        expect(cut ? trapped : drew, what);
    }
}

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_buffers(d, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);
    circle_cache();
    mask_short_pool();
    glyph_rows();
    masked_opacity_words();
    colour_fill_exact();
    colour_fill_empty();
    scaled_a8_rows();
    guarded_kinds();
#if LUMILANG_PIXEL_METER
    pixel_meter(lv_screen_active());
#endif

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

#else   /* TEST_LVGL_UNREAD: patch 0037 */

/* The engine's picture formats and header check, compiled as lumilang.c compiles them; its pictures may be twice the surface. */
#define LUMILANG_AMALGAMATION 1
#include "lumilang_parts.h"
static int32_t surface_width(void) { return 16; }
static int32_t surface_height(void) { return 16; }
#include "lumilang_image_bin.inc"

#if defined(LUMILANG_LV_NO_UNREAD) && LUMILANG_LV_NO_UNREAD
#define UNREAD_CUT true
#else
#define UNREAD_CUT false
#endif

#define FORMAT_COUNT (sizeof IMAGE_CF / sizeof IMAGE_CF[0])

static int failures;
static uint8_t picture_bytes[16 * 16 * 4 + 1024];
static uint16_t layer_pixels[32 * 32];

static void expect(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

typedef enum { CASE_PICTURE, CASE_USE_INDEXED, CASE_PREMULTIPLY, CASE_STRIDE_ALIGN, CASE_LETTER } unread_kind_t;

typedef struct {
    unread_kind_t kind;
    lv_color_format_t format;
    uint16_t flags;
    bool cut;
    const char *name;
} unread_case_t;

/* The 12 header bytes a document carries for a 16 by 16 picture of `format`, read back as the engine reads them. */
static lv_image_header_t header_for(lv_color_format_t format, uint16_t flags)
{
    uint16_t stride = (uint16_t) lv_draw_buf_width_to_stride(16, format);
    uint8_t bytes[IMAGE_HEADER] = { LV_IMAGE_HEADER_MAGIC, (uint8_t) format, flags & 0xff, flags >> 8, 16, 0, 16, 0, stride & 0xff, stride >> 8 };
    return header_of(bytes);
}

/* lv_image_decoder_open() of the case's picture over zeroed bytes (a palette of zeros draws transparent black): whether it decoded. */
static bool decoded(const unread_case_t *which)
{
    lv_image_header_t header = header_for(which->format, which->flags);
    size_t size = image_bytes(&header);
    if (size == 0) {   /* a format the engine refuses: as LVGL would size it */
        size = header.stride * header.h + (LV_COLOR_FORMAT_IS_INDEXED(header.cf) ? (4u << lv_color_format_get_bpp(header.cf)) : 0);
    }
    if (size > sizeof picture_bytes) _exit(6);
    lv_image_dsc_t picture = { .header = header, .data_size = (uint32_t) size, .data = picture_bytes };
    lv_image_decoder_args_t args = { .use_indexed = which->kind == CASE_USE_INDEXED, .premultiply = which->kind == CASE_PREMULTIPLY,
                                     .stride_align = which->kind == CASE_STRIDE_ALIGN };
    lv_image_decoder_dsc_t decoder;
    if (lv_image_decoder_open(&decoder, &picture, &args) != LV_RESULT_OK) return false;
    lv_image_decoder_close(&decoder);
    return true;
}

/* A LETTER task in a layer of its own over a 32 by 32 buffer, dispatched here since no display is refreshing. */
static void letter(void)
{
    static lv_draw_buf_t buffer;
    lv_draw_buf_init(&buffer, 32, 32, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO, layer_pixels, sizeof layer_pixels);
    lv_display_t *display = lv_display_create(32, 32);
    lv_layer_t layer;
    lv_layer_init(&layer);
    layer.draw_buf = &buffer;
    layer.display = display;
    layer.color_format = LV_COLOR_FORMAT_RGB565;
    layer.buf_area = layer._clip_area = layer.phy_clip_area = (lv_area_t) { 0, 0, 31, 31 };
    lv_draw_letter_dsc_t glyph;
    lv_draw_letter_dsc_init(&glyph);
    glyph.unicode = 'A';
    glyph.font = &lv_font_montserrat_14;
    glyph.color = lv_color_black();
    lv_draw_letter(&layer, &glyph, &(lv_point_t) { 8, 8 });
    layer.all_tasks_added = true;
    for (int attempt = 0; layer.draw_task_head; attempt++) {
        if (attempt == 100) _exit(5);   /* a task no unit took: never hang the test */
        lv_draw_dispatch_layer(display, &layer);
    }
}

/* In a child, since the trap aborts: exit 0 when the case ran (a picture decoded), 3 when a picture was refused, 5 when a task stuck,
 * 6 when the picture outgrows picture_bytes. */
static void unread_child(const unread_case_t *which)
{
    if (!freopen("/dev/null", "w", stderr)) _exit(4);   /* the trap's report is the expected outcome, not noise */
    if (which->kind == CASE_LETTER) {
        letter();
        _exit(0);
    }
    _exit(decoded(which) ? 0 : 3);
}

static void run_case(const unread_case_t *which)
{
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) unread_child(which);
    int status = 0;
    bool ended = child > 0 && waitpid(child, &status, 0) == child;
    bool trapped = ended && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    bool ran = ended && WIFEXITED(status) && (WEXITSTATUS(status) == 0 || (WEXITSTATUS(status) == 3 && which->cut));
    bool cut = which->cut && UNREAD_CUT;
    char what[160];
    if (ended && WIFEXITED(status) && WEXITSTATUS(status) == 6) {
        snprintf(what, sizeof what, "%s: its picture outgrows the test's %zu B buffer", which->name, sizeof picture_bytes);
        expect(false, what);
        return;
    }
    snprintf(what, sizeof what, "%s %s (0037)", which->name, cut ? "asserts under the trap with LUMILANG_LV_NO_UNREAD set" : "runs without an assert");
    expect(cut ? trapped : ran, what);
}

int main(void)
{
    lv_init();
    static const unread_case_t named_cases[] = {
        { CASE_PICTURE, LV_COLOR_FORMAT_RGB565, LV_IMAGE_FLAGS_COMPRESSED, true, "a compressed picture" },
        { CASE_PICTURE, LV_COLOR_FORMAT_I8, 0, true, "an I8 picture" },
        { CASE_PICTURE, LV_COLOR_FORMAT_A1, 0, true, "an A1 picture" },
        { CASE_PICTURE, LV_COLOR_FORMAT_A2, 0, true, "an A2 picture" },
        { CASE_PICTURE, LV_COLOR_FORMAT_A4, 0, true, "an A4 picture" },
        { CASE_USE_INDEXED, LV_COLOR_FORMAT_I4, 0, true, "indexed output of an I4 picture" },
        { CASE_USE_INDEXED, LV_COLOR_FORMAT_RGB565, 0, false, "indexed output asked of an RGB565 picture" },
        { CASE_PICTURE, LV_COLOR_FORMAT_A8, LV_IMAGE_FLAGS_USER1, false, "a 2x icon of the panel (A8, USER1: mdigen.py)" },
        { CASE_PREMULTIPLY, LV_COLOR_FORMAT_ARGB8888, 0, true, "a premultiplied decode" },
        { CASE_STRIDE_ALIGN, LV_COLOR_FORMAT_RGB565, 0, true, "a stride-aligned decode" },
        { CASE_LETTER, LV_COLOR_FORMAT_RGB565, 0, true, "a LETTER task" },
    };
    for (size_t case_index = 0; case_index < sizeof named_cases / sizeof named_cases[0]; case_index++) {
        const unread_case_t *which = &named_cases[case_index];
        run_case(which);
        if (which->cut && which->kind == CASE_PICTURE) {   /* the engine never hands LVGL such a picture */
            lv_image_header_t header = header_for(which->format, which->flags);
            char what[128];
            snprintf(what, sizeof what, "the engine refuses %s (lumilang_image_bin.inc)", which->name);
            expect(image_bytes(&header) == 0, what);
        }
    }
    expect(FORMAT_COUNT > 0, "the engine's IMAGE_CF names at least one format");
    for (size_t format_index = 0; format_index < FORMAT_COUNT; format_index++) {
        char name[64];
        snprintf(name, sizeof name, "the engine's picture format 0x%02x", IMAGE_CF[format_index].cf);
        unread_case_t taken = { CASE_PICTURE, IMAGE_CF[format_index].cf, 0, false, name };
        lv_image_header_t header = header_for(taken.format, 0);
        char what[128];
        snprintf(what, sizeof what, "%s passes the engine's header check", name);
        expect(image_bytes(&header) != 0, what);
        run_case(&taken);
    }
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}

#endif
