/* What the nm-epd-420 flush puts on the wire, rendered by real LVGL into a buffer sized and read
 * through panel/main/epd_frame.h exactly as panel_display.c's flush_epd() does. @req HW-23 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_frame.h"

#define W 400 /* boards/nm-epd-420.yml */
#define H 300
#define STRIDE (W / 8)

static uint8_t wire[STRIDE * H];
static lv_area_t sent;
static int flushes;
static int failures;

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    sent = *a;
    flushes++;
    memcpy(wire, epd_frame_pixels(px), (size_t) lv_area_get_width(a) / 8 * (size_t) lv_area_get_height(a));
    lv_display_flush_ready(d);
}

static void expect(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static void black(lv_obj_t *scr, int x, int y)
{
    lv_obj_t *o = lv_obj_create(scr);
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, 8, 1);
}

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    size_t bytes = epd_frame_bytes(W, H);
    uint8_t *buf = aligned_alloc(4, (bytes + 3) & ~(size_t) 3);
    epd_frame_attach(d, buf, bytes);
    lv_display_set_flush_cb(d, flush);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    black(scr, 0, 0);
    black(scr, W - 8, H - 1);
    lv_obj_clean(lv_layer_top()); /* the host config's perf overlay */
    lv_obj_clean(lv_layer_sys());
    memset(wire, 0x55, sizeof wire);
    lv_refr_now(NULL);

    expect(flushes == 1, "one flush per redraw");
    expect(sent.x1 == 0 && sent.y1 == 0 && sent.x2 == W - 1 && sent.y2 == H - 1,
           "the flush covers the whole screen, every row");
    expect(wire[0] == 0x00 && wire[1] == 0xff, "the first byte on the wire is the top-left 8 pixels");
    expect(wire[sizeof wire - 1] == 0x00, "the last byte on the wire is the bottom-right 8 pixels");
    size_t odd = 1;
    while (odd < sizeof wire - 1 && wire[odd] == 0xff)
        odd++;
    if (odd < sizeof wire - 1)
        printf("  byte %zu (row %zu) is %02x\n", odd, odd / STRIDE, wire[odd]);
    expect(odd == sizeof wire - 1, "every other byte is white: no palette bytes, no shift");
    free(buf);
    printf("%s\n", failures ? "FAIL" : "ok    test_epd_frame");
    return failures != 0;
}
