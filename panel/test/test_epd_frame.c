/* What the nm-epd-420 flush puts on the wire, rendered by real LVGL into a buffer sized and read
 * through panel/main/epd_frame.h exactly as panel_display.c's flush_epd() does, then sent through
 * panel/main/epd_ssd1683.h's command stream as epd_panel.c sends it. @req HW-23 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "epd_frame.h"
#include "epd_ssd1683.h"

#define W 400 /* boards/nm-epd-420.yml */
#define H 300
#define STRIDE (W / 8)

static uint8_t wire[STRIDE * H];
static lv_area_t sent;
static int flushes;
static int failures;

/* The SSD1683 command stream, as epd_panel.c's send() would put it on the SPI bus. */
#define LOG_MAX 64
static struct { int cmd; uint8_t d[4]; size_t n; const uint8_t *px; } log_[LOG_MAX];
static int logged;

static void capture(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    (void) ctx;
    if (logged == LOG_MAX)
        return;
    log_[logged].cmd = cmd;
    log_[logged].n = n;
    log_[logged].px = n > 4 ? d : NULL;
    if (d && n <= 4)
        memcpy(log_[logged].d, d, n);
    logged++;
}

static int find(int cmd, int from)
{
    for (int i = from; i < logged; i++)
        if (log_[i].cmd == cmd)
            return i;
    return -1;
}

static int has(int cmd, size_t n, const uint8_t *want)
{
    int i = find(cmd, 0);
    return i >= 0 && log_[i].n == n && (!want || !memcmp(log_[i].d, want, n));
}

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

/* The SSD1683 command stream for that frame: geometry, RAM, refresh kind. */
static void check_stream(const uint8_t *frame)
{
    epd_ssd1683_t e = {.send = capture, .width = W, .height = H};
    epd_ssd1683_swreset(&e);
    expect(logged == 1 && log_[0].cmd == 0x12, "SWRESET goes alone: the controller ignores commands until BUSY falls");
    epd_ssd1683_init(&e);
    expect(has(0x01, 3, (const uint8_t[]) {0x2b, 0x01, 0x00}), "init drives all 300 gate lines (MUX 299)");
    logged = 0;
    expect(epd_ssd1683_frame(&e, frame, NULL), "the first frame after init is a full refresh");
    expect(has(0x44, 2, (const uint8_t[]) {0x00, W / 8 - 1}), "the RAM window spans 400 columns, 50 bytes");
    expect(has(0x45, 4, (const uint8_t[]) {0x00, 0x00, (H - 1) & 0xff, (H - 1) >> 8}), "the RAM window spans 300 rows");
    int bw = find(0x24, 0);
    expect(bw >= 0 && log_[bw].px == frame && log_[bw].n == STRIDE * H,
           "RAM 0x24 gets the LVGL frame itself: 15000 bytes, palette skipped");
    expect(bw > 0 && log_[bw - 1].cmd == 0x4f && log_[bw - 2].cmd == 0x4e, "each RAM write starts at the origin");
    expect(has(0x21, 2, (const uint8_t[]) {0x40, 0x00}), "a full refresh bypasses the old-image RAM: no red plane");
    expect(has(0x22, 1, (const uint8_t[]) {0xf7}) && log_[logged - 1].cmd == 0x20,
           "a full refresh loads the OTP LUT and ends with the update command");
    int partials = 0, fulls = 0;
    for (int i = 0; i < EPD_PARTIALS_PER_FULL + 1; i++) {
        logged = 0;
        if (epd_ssd1683_frame(&e, frame, frame))
            fulls++;
        else
            partials++;
    }
    expect(partials == EPD_PARTIALS_PER_FULL && fulls == 1, "ten partial refreshes, then a full one");
    logged = 0;
    epd_ssd1683_frame(&e, frame, wire);
    int old = find(0x26, 0), cur = find(0x24, 0);
    expect(old >= 0 && cur > old && log_[old].px == wire && has(0x22, 1, (const uint8_t[]) {0xfc}),
           "a partial refresh sends what the glass shows to 0x26, then the new frame, mode 2");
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

    check_stream(epd_frame_pixels(buf));
    free(buf);
    printf("%s\n", failures ? "FAIL" : "ok    test_epd_frame");
    return failures != 0;
}
