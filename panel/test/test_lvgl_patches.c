/* panel/main/patches/lvgl/0001 on the host LVGL: a rotated image whose scratch rows the pool
 * cannot hold fails its draw task, the frame still renders, and the image draws again once the
 * pool has room. Unpatched, the same frame dies in LV_ASSERT_MALLOC (abort). @req CAP-1 */
#include <stdio.h>
#include <stdlib.h>

#include "lvgl.h"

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

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_buffers(d, fb, NULL, sizeof fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);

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
