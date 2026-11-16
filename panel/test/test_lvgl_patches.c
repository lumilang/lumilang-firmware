/* panel/main/patches/lvgl/ on the host LVGL. 0001 (CAP-1): a rotated image the pool cannot hold scratch rows for
 * fails its draw task. 0007: circle cache outlives a refresh; a circle the pool cannot hold skips its mask. 0008: a glyph expands only rows drawn.
 * 0012-0014 (UI-92): held areas, scrollbars, the 33rd area joined into bounds. 0017 (UI-95): a masked fill at an opacity skips four uncovered pixels at once. 0018 (UI-126): the
 * style cache finds every property it marks 4 to a bit. 0019 (UI-127): areas join when a saved band outweighs added pixels.
 * 0029: a scaled, unturned A8 picture's rows draw the pixels the four taps of the general transform draw. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* A display drawn in 10-line bands, as a panel draws, for the invalid-area tests; the default one is restored after. */
static lv_display_t *band_display(void)
{
    static uint16_t band[W * 10];
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_buffers(d, band, NULL, sizeof band, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    return d;
}

static void band_done(lv_display_t *d, lv_display_t *was)
{
    lv_refr_now(d);
    lv_display_delete(d);
    lv_display_set_default(was);
}

/* Twenty bars that each grow in one update: each old box lies inside its new one. Unpatched, the 40 areas pass
 * LVGL's 32 and the whole screen is kept; with 0012 the 33rd drops the sixteen old boxes the grown ones hold, and
 * no area past the bars is kept. */
static void inv_held(void)
{
    lv_display_t *was = lv_display_get_default(), *d = band_display();
    lv_refr_now(d);
    for (int32_t i = 0; i < 20; i++) {
        lv_area_t old = { 2, i * 4, 4, i * 4 + 1 }, grown = { 2, i * 4, 8 + i, i * 4 + 1 };
        lv_inv_area(d, &old);
        lv_inv_area(d, &grown);
    }
    lv_area_t bars = { 2, 0, 27, 77 };
    bool in = true;
    for (uint32_t i = 0; i < d->inv_p; i++) in &= lv_area_is_in(&d->inv_areas[i], &bars, 0);
    expect(d->inv_p == 24 && in, "twenty bars that grow keep 24 areas on the bars, not the screen");
    lv_area_t apart = { 100, 100, 101, 101 };
    lv_inv_area(d, &apart);
    expect(d->inv_p == 25, "an area holding none of them is added as before");
    band_done(d, was);
}

/* Five cards stacked in a scrolled box, the last below the fold. It shrinks: what the box spans shrinks and its bar
 * grows. Unpatched, lv_obj_refr_size() invalidates no bar for a child outside the view. */
static void bars_follow(void)
{
    lv_display_t *was = lv_display_get_default(), *d = band_display();
    lv_obj_t *list = lv_obj_create(lv_display_get_screen_active(d));
    lv_obj_set_size(list, W, H);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_style_width(list, 8, LV_PART_SCROLLBAR);   /* no theme gives the bar a width */
    lv_obj_t *card[5];
    for (int i = 0; i < 5; i++) {
        card[i] = lv_obj_create(list);
        lv_obj_set_size(card[i], W - 40, 100);
        lv_obj_set_pos(card[i], 0, i * 110);
    }
    lv_refr_now(d);
    lv_obj_set_height(card[4], 40);
    lv_obj_update_layout(list);
    lv_area_t hor, ver;
    lv_obj_get_scrollbar_area(list, &hor, &ver);
    bool held = false;
    for (uint32_t i = 0; i < d->inv_p; i++) held |= lv_area_is_in(&ver, &d->inv_areas[i], 0);
    expect(lv_area_get_size(&ver) > 0 && held, "a card below the fold that shrinks redraws the bar where it now is");
    band_done(d, was);
}

/* Thirty-three boxes apart, all in the top left quarter: the 33rd leaves one area, their bounds, not the screen. */
static void overflow_joins(void)
{
    lv_display_t *was = lv_display_get_default(), *d = band_display();
    lv_refr_now(d);
    for (int32_t i = 0; i < 33; i++) {
        lv_area_t a = { (i % 11) * 6, (i / 11) * 6, (i % 11) * 6 + 2, (i / 11) * 6 + 2 };
        lv_inv_area(d, &a);
    }
    lv_area_t box = { 0, 0, 10 * 6 + 2, 2 * 6 + 2 };
    expect(d->inv_p == 1 && lv_area_is_equal(&d->inv_areas[0], &box), "a 33rd area joins all into their bounds, not the screen");
    band_done(d, was);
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

/* 0029: random A8 pictures of 1-140 px, scaled 1/32-12x on each axis about a corner or a point inside, their rows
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
    expect(differ == 0, "a scaled, unturned A8 picture's rows draw the four-tap pixels (0029)");
}

/* What a band paints in join_slack(): four rounded, bordered boxes. */
static uint16_t banded[2][W * H];
static int band_target;
static void band_copy(lv_display_t *display, const lv_area_t *area, uint8_t *px)
{
    int32_t width = lv_area_get_width(area);
    for (int32_t y = area->y1; y <= area->y2; y++)
        memcpy(&banded[band_target][y * W + area->x1], px + (size_t) (y - area->y1) * width * 2, (size_t) width * 2);
    lv_display_flush_ready(display);
}

static void four_boxes(lv_obj_t *screen)
{
    lv_obj_clean(screen);
    lv_obj_set_style_bg_color(screen, lv_color_white(), 0);
    for (int box = 0; box < 4; box++) {
        lv_obj_t *object = lv_obj_create(screen);
        lv_obj_set_style_bg_color(object, lv_color_hex(0x3366CC), 0);
        lv_obj_set_style_border_width(object, 3, 0);
        lv_obj_set_style_radius(object, 12, 0);
        lv_obj_set_size(object, 100, 70);
        lv_obj_set_pos(object, (box % 2) * 120 + 8, (box / 2) * 80 + 4);
    }
}

/* 0018 (@req UI-126): every built-in property set alone, read back through the cache. A missed mark returns the
 * default instead. The value is a pointer to zeroes, so no property reads past it; nothing is drawn or laid out. */
static uint8_t style_zeroes[256];
static lv_style_value_t style_value(void)
{
    lv_style_value_t value;
    lv_memzero(&value, sizeof value);
    value.ptr = style_zeroes;
    return value;
}

static bool style_found(lv_obj_t *object, lv_part_t part, lv_style_prop_t property)
{
    return lv_obj_get_style_prop(object, part, property).ptr == style_zeroes;
}

static void style_cache_read_back(lv_obj_t *screen)
{
    static const lv_part_t parts[] = { LV_PART_MAIN, LV_PART_SCROLLBAR };
    static lv_style_t added, other;
    int missed = 0, checked = 0;
    for (lv_style_prop_t property = 1; property < LV_STYLE_NUM_BUILT_IN_PROPS; property++) {
        for (unsigned part_index = 0; part_index < sizeof parts / sizeof parts[0]; part_index++) {
            lv_part_t part = parts[part_index];
            lv_obj_t *local = lv_obj_create(screen);
            lv_obj_set_local_style_prop(local, property, style_value(), part);
            missed += !style_found(local, part, property);

            lv_style_init(&added);
            lv_style_set_prop(&added, property, style_value());
            lv_obj_t *styled = lv_obj_create(screen);
            lv_obj_add_style(styled, &added, part);
            missed += !style_found(styled, part, property);

            lv_style_const_prop_t const_props[] = { { .prop = property, .value = style_value() }, LV_STYLE_CONST_PROPS_END };
            lv_style_t constant;
            lv_style_init(&constant);
            constant.values_and_props = const_props;
            constant.prop_cnt = 255; /* LV_STYLE_CONST_INIT's marker and groups */
            constant.has_group = 0xFFFFFFFF;
            lv_obj_t *const_styled = lv_obj_create(screen);
            lv_obj_add_style(const_styled, &constant, part);
            missed += !style_found(const_styled, part, property);

            /* a second style removed, or disabled, rebuilds the cache from the styles left */
            lv_style_init(&other);
            lv_style_set_opa(&other, LV_OPA_50);
            lv_obj_add_style(styled, &other, part);
            lv_obj_remove_style(styled, &other, part);
            missed += !style_found(styled, part, property);
            lv_obj_add_style(const_styled, &other, part);
            lv_obj_style_set_disabled(const_styled, &other, part, true);
            missed += !style_found(const_styled, part, property);
            checked += 5;

            lv_obj_delete(local);
            lv_obj_delete(styled);
            lv_obj_delete(const_styled);
            lv_style_reset(&added);
            lv_style_reset(&other);
        }
    }
    lv_obj_t *parent = lv_obj_create(screen);
    lv_obj_set_local_style_prop(parent, LV_STYLE_TEXT_LETTER_SPACE, style_value(), LV_PART_MAIN);
    lv_obj_t *child = lv_obj_create(parent);
    missed += !style_found(child, LV_PART_MAIN, LV_STYLE_TEXT_LETTER_SPACE)
              + !style_found(child, LV_PART_SCROLLBAR, LV_STYLE_TEXT_LETTER_SPACE);
    checked += 2;
    lv_obj_delete(parent);

    /* custom properties up to 255: one set on MAIN survives a rebuild of the other parts' cache */
    lv_style_prop_t custom = lv_style_register_prop(LV_STYLE_PROP_FLAG_NONE);
    while (custom != LV_STYLE_PROP_INV && custom < 250) custom = lv_style_register_prop(LV_STYLE_PROP_FLAG_NONE);
    lv_obj_t *holder = lv_obj_create(screen);
    lv_obj_set_local_style_prop(holder, custom, style_value(), LV_PART_MAIN);
    lv_style_init(&other);
    lv_style_set_opa(&other, LV_OPA_50);
    lv_obj_add_style(holder, &other, LV_PART_SCROLLBAR);
    lv_obj_remove_style(holder, &other, LV_PART_SCROLLBAR);
    missed += custom == LV_STYLE_PROP_INV || !style_found(holder, LV_PART_MAIN, custom);
    checked++;
    lv_obj_delete(holder);
    lv_style_reset(&other);
    printf("      style cache: %d of %d properties read back\n", checked - missed, checked);
    expect(missed == 0, "every property set locally, in a style or a const style, on main or scrollbar, reads back (0018)");
}

/* 0019 (@req UI-127): two 10x10 boxes 10 px apart in one band. Their union adds 100 px and saves a band: joined at a
 * slack of 200, apart at 50 and at 0 (LVGL's join). Two full-width strips 100 lines apart never join: their union is
 * eleven bands for two. The pixels are those of the areas drawn apart. */
static uint32_t join_flushes;
static void join_flush(lv_display_t *display, const lv_area_t *area, uint8_t *px)
{
    join_flushes++;
    band_copy(display, area, px);
}

static uint32_t join_frame(lv_display_t *display, uint32_t slack, const lv_area_t *areas, int count)
{
    extern uint32_t lv_refr_join_slack_px;
    lv_refr_join_slack_px = slack;
    join_flushes = 0;
    for (int index = 0; index < count; index++) lv_inv_area(display, &areas[index]);
    lv_refr_now(display);
    lv_refr_join_slack_px = 0;
    return join_flushes;
}

static void join_slack(void)
{
    lv_display_t *was = lv_display_get_default();
    lv_display_t *display = band_display();
    lv_display_set_flush_cb(display, join_flush);
    four_boxes(lv_display_get_screen_active(display));
    band_target = 0;
    lv_refr_now(display);
    const lv_area_t boxes[2] = { { 10, 20, 19, 29 }, { 30, 20, 39, 29 } };
    const lv_area_t strips[2] = { { 0, 0, W - 1, 4 }, { 0, 100, W - 1, 104 } };
    expect(join_frame(display, 0, boxes, 2) == 2, "at slack 0 two boxes apart are drawn apart, as LVGL draws them");
    expect(join_frame(display, 50, boxes, 2) == 2, "at slack 50 the 100 px their union adds keep them apart");
    memcpy(banded[1], banded[0], sizeof banded[0]);
    expect(join_frame(display, 200, boxes, 2) == 1, "at slack 200 the two boxes are drawn as one area");
    expect(memcmp(banded[0], banded[1], sizeof banded[0]) == 0, "the joined area draws the pixels the two did");
    expect(join_frame(display, 100000, strips, 2) == 2, "two strips whose union is eleven bands never join");
    lv_display_delete(display);
    lv_display_set_default(was);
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

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_buffers(d, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);
    circle_cache(lv_screen_active());
    mask_short_pool();
    glyph_rows();
    inv_held();
    bars_follow();
    overflow_joins();
    masked_opacity_words();
    scaled_a8_rows();
    style_cache_read_back(lv_screen_active());
    join_slack();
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
