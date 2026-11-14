/* What the nm-epd-420 and trmnl-og-75 flushes put on the wire, rendered by real LVGL into a buffer sized and packed
 * through panel/main/epd_frame.h exactly as panel_display.c's flush_epd() does, then sent through
 * components/board_io/include/epd_ssd1683.h's or epd_uc8179.h's command stream as epd_panel.c sends it. @req HW-23 @req UI-96 @req HW-46 @req UI-102 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "confirm_pattern.h"
#include "epd_frame.h"
#include "epd_ssd1683.h"
#include "epd_variant.h"
#include "epd_uc8179.h"
#include "lumilang.h"
#include "lumilang_dump.h"
#include "lumilang_theme.h"

#define W 400 /* boards/nm-epd-420.yml */
#define H 300
#define STRIDE (W / 8)

static uint8_t wire[STRIDE * H];
static lv_area_t sent;
static int flushes;
static uint32_t greys;
bool lumilang_tree_find_debug(const char *id, size_t len, lv_area_t *box);   /* a record's box by its id (lumilang_tree_dump.inc) */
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
    greys = epd_frame_pack(px, lv_area_get_width(a), lv_area_get_height(a), wire);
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
    expect(bw >= 0 && log_[bw].px == frame && log_[bw].n == STRIDE * H, "RAM 0x24 gets the packed frame: 15000 bytes");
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

/* --- trmnl-og-75: UC8179, 800x480 (boards/trmnl-og-75.yml), through components/board_io/include/epd_uc8179.h --- */
#define UW 800
#define UH 480
#define USTRIDE (UW / 8)

static uint8_t uwire[USTRIDE * UH];
static int uflushes;

/* Each command with every data byte sent for it, continuations (-1) appended, as the bus carries them. */
static struct { int cmd; uint8_t *d; size_t n; } ulog[LOG_MAX];
static int ulogged;

static void ucapture(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    (void) ctx;
    if (cmd < 0 && ulogged) {
        ulog[ulogged - 1].d = realloc(ulog[ulogged - 1].d, ulog[ulogged - 1].n + n);
        memcpy(ulog[ulogged - 1].d + ulog[ulogged - 1].n, d, n);
        ulog[ulogged - 1].n += n;
    } else if (cmd >= 0 && ulogged < LOG_MAX) {
        ulog[ulogged].cmd = cmd;
        ulog[ulogged].n = n;
        ulog[ulogged].d = n ? malloc(n) : NULL;
        if (n)
            memcpy(ulog[ulogged].d, d, n);
        ulogged++;
    }
}

static void uclear(void)
{
    while (ulogged)
        free(ulog[--ulogged].d);
}

static int uat(int cmd)
{
    for (int i = 0; i < ulogged; i++)
        if (ulog[i].cmd == cmd)
            return i;
    return -1;
}

static int usent(int cmd, size_t n, const uint8_t *want)
{
    int i = uat(cmd);
    return i >= 0 && ulog[i].n == n && !memcmp(ulog[i].d, want, n);
}

/* Rows y0..y1 of byte columns bx0..bx1 of `px`: the plane the controller should have received at log entry i. */
static int plane_is(int i, const uint8_t *px, int bx0, int bx1, int y0, int y1)
{
    size_t n = (size_t) (bx1 - bx0 + 1);
    if (i < 0 || ulog[i].n != n * (size_t) (y1 - y0 + 1))
        return 0;
    for (int y = y0; y <= y1; y++)
        if (memcmp(ulog[i].d + (size_t) (y - y0) * n, px + (size_t) y * USTRIDE + bx0, n))
            return 0;
    return 1;
}

static void uflush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uflushes++;
    expect(a->x1 == 0 && a->y1 == 0 && a->x2 == UW - 1 && a->y2 == UH - 1, "the 800x480 flush is the whole screen");
    expect(!epd_frame_pack(px, UW, UH, uwire), "the 800x480 frame is black and white");
    lv_display_flush_ready(d);
}

static void uc_diff(void)
{
    static uint8_t a[USTRIDE * UH], b[USTRIDE * UH];
    epd_uc_win_t w;
    memset(a, 0xff, sizeof a);
    memcpy(b, a, sizeof b);
    expect(!epd_uc8179_diff(a, b, UW, UH, &w), "two equal frames have no window");
    b[0] = 0x7f;
    b[sizeof b - 1] = 0xfe;
    expect(epd_uc8179_diff(a, b, UW, UH, &w) && w.bx0 == 0 && w.bx1 == USTRIDE - 1 && w.y0 == 0 && w.y1 == UH - 1,
           "opposite corners make the whole screen the window");
    memcpy(b, a, sizeof b);
    b[200 * USTRIDE + 37] = 0x00;
    expect(epd_uc8179_diff(a, b, UW, UH, &w) && w.bx0 == 37 && w.bx1 == 37 && w.y0 == 200 && w.y1 == 200,
           "one changed byte is a one-byte window");
}

static void uc_init(epd_uc8179_t *e)
{
    epd_uc8179_init(e);
    expect(usent(UC_PWR, 4, (const uint8_t[]) {0x07, 0x07, 0x3f, 0x3f}), "PWR: internal supplies, 20 V gates, 15 V sources");
    expect(usent(UC_PSR, 1, (const uint8_t[]) {0x1f}), "PSR: LUT from OTP, black/white KW mode, booster on");
    expect(usent(UC_TRES, 4, (const uint8_t[]) {0x03, 0x20, 0x01, 0xe0}), "TRES: 800 sources by 480 gates");
    expect(usent(UC_CDI, 2, (const uint8_t[]) {0x21, 0x07}), "CDI: DDX=01 so a 1 bit is white, white border");
    expect(uat(UC_PON) < 0 && uat(UC_DRF) < 0, "init neither powers the drivers nor refreshes");
    uclear();
}

static void uc_full(epd_uc8179_t *e, const uint8_t *first)
{
    bool full = false;
    expect(epd_uc8179_frame(e, first, NULL, &full) && full, "the first frame after init is a full refresh");
    int pon = uat(UC_PON), d1 = uat(UC_DTM1), d2 = uat(UC_DTM2);
    expect(usent(UC_CCSET, 1, (const uint8_t[]) {0x00}) && uat(UC_CCSET) < pon,
           "a full refresh uses the sensed temperature, set before PON senses it");
    expect(pon >= 0 && uat(EPD_UC_WAIT) == pon + 1 && d1 > pon, "PON, then wait for BUSY_N, then data");
    expect(plane_is(d1, first, 0, USTRIDE - 1, 0, UH - 1) && plane_is(d2, first, 0, USTRIDE - 1, 0, UH - 1),
           "OLD and NEW each get the packed frame: 48000 bytes");
    expect(uat(UC_PTIN) < 0 && ulog[ulogged - 1].cmd == UC_DRF, "no partial window; DRF is the last command");
    uclear();
    epd_uc8179_rest(e);
    expect(ulogged == 1 && ulog[0].cmd == UC_POF, "after a full refresh: power off, nothing else");
    uclear();
    expect(!epd_uc8179_frame(e, first, first, &full) && ulogged == 0, "an unchanged frame sends nothing");
}

/* `second` is `first` with the 16x10 box at 400,100 moved to 403,100: bytes 50..52 of rows 100..109 differ. */
static void uc_partial(epd_uc8179_t *e, const uint8_t *first, const uint8_t *second)
{
    bool full = true;
    expect(epd_uc8179_frame(e, second, first, &full) && !full, "a moved box is a partial refresh");
    int ts = uat(UC_TSSET), ptin = uat(UC_PTIN);
    expect(usent(UC_CCSET, 1, (const uint8_t[]) {0x02}) && usent(UC_TSSET, 1, (const uint8_t[]) {0x6e})
               && uat(UC_CCSET) < ts && ts < uat(UC_PON),
           "a partial forces temperature 110 before PON, picking the OTP's partial waveform");
    expect(ptin > uat(UC_PON) && uat(UC_PTL) > ptin, "PTIN, then the window");
    expect(usent(UC_PTL, 9, (const uint8_t[]) {0x01, 0x90, 0x01, 0xa7, 0x00, 100, 0x00, 109, 0x01}),
           "PTL: x 400..423 on 8-pixel banks, rows 100..109, gates scan all");
    expect(plane_is(uat(UC_DTM1), first, 50, 52, 100, 109), "OLD is what the glass shows, window only");
    expect(plane_is(uat(UC_DTM2), second, 50, 52, 100, 109), "NEW is the new frame, window only");
    uclear();
    epd_uc8179_rest(e);
    expect(ulogged == 2 && ulog[0].cmd == UC_PTOUT && ulog[1].cmd == UC_POF, "after a partial: PTOUT, then POF");
    uclear();
}

static void uc_cadence(epd_uc8179_t *e, const uint8_t *first, const uint8_t *second)
{
    int partials = 1, fulls = 0;
    bool full;
    for (int i = 0; i < EPD_UC_PARTIALS_PER_FULL; i++) {
        epd_uc8179_frame(e, i & 1 ? second : first, i & 1 ? first : second, &full);
        fulls += full;
        partials += !full;
        uclear();
    }
    expect(partials == EPD_UC_PARTIALS_PER_FULL && fulls == 1, "ten partial refreshes, then a full one");
    epd_uc8179_sleep(e);
    expect(ulogged == 3 && ulog[0].cmd == UC_POF && ulog[1].cmd == EPD_UC_WAIT
               && usent(UC_DSLP, 1, (const uint8_t[]) {0xa5}) && e->partials < 0,
           "deep sleep: POF, wait, DSLP with its A5 check code; the next frame is full");
    uclear();
}

static void check_uc8179(void)
{
    static uint8_t first[USTRIDE * UH], second[USTRIDE * UH];
    lv_display_t *d = lv_display_create(UW, UH);
    size_t bytes = epd_frame_bytes(UW, UH);
    expect(bytes == UW * UH && epd_frame_packed_bytes(UW, UH) == sizeof uwire,
           "the 800x480 frame: 384000 bytes of L8 drawn, 48000 packed");
    uint8_t *buf = aligned_alloc(4, (bytes + 3) & ~(size_t) 3);
    epd_frame_attach(d, buf, bytes);
    lv_display_set_flush_cb(d, uflush);
    lv_display_set_default(d);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_t *box = lv_obj_create(scr);
    lv_obj_remove_style_all(box);
    lv_obj_set_style_bg_color(box, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_pos(box, 400, 100);
    lv_obj_set_size(box, 16, 10);
    lv_obj_clean(lv_layer_top());
    lv_obj_clean(lv_layer_sys());
    lv_refr_now(d);
    memcpy(first, uwire, sizeof first);
    expect(uflushes == 1 && first[0] == 0xff && first[100 * USTRIDE + 50] == 0x00 && first[100 * USTRIDE + 52] == 0xff,
           "a 16-pixel box at x 400 is bytes 50 and 51 of its row, the rest white");
    lv_obj_set_pos(box, 403, 100);
    lv_refr_now(d);
    memcpy(second, uwire, sizeof second);

    uc_diff();
    epd_uc8179_t e = {.send = ucapture, .width = UW, .height = UH, .partials = -1};
    uc_init(&e);
    uc_full(&e, first);
    uc_partial(&e, first, second);
    uc_cadence(&e, first, second);
    free(buf);
}

/* The pack itself: 0 and 255 exactly, anything else counted and put at EPD_FRAME_MID. */
static void check_pack(void)
{
    uint8_t l8[2][16], out[2][2];
    memset(l8, 255, sizeof l8);
    l8[0][0] = 0;
    l8[1][15] = 0;
    expect(!epd_frame_pack(&l8[0][0], 16, 2, &out[0][0]) && out[0][0] == 0x7f && out[0][1] == 0xff && out[1][1] == 0xfe,
           "0 and 255 pack exactly, MSB first, 1 = white");
    l8[0][1] = 127;
    l8[0][2] = 128;
    expect(epd_frame_pack(&l8[0][0], 16, 2, &out[0][0]) == 2 && out[0][0] == 0x3f, "127 and 128 are counted, split at the mid");
    uint8_t odd[1][16] = {{0, 0, 0, 0, 0, 0, 0, 0, 0}};
    expect(!epd_frame_pack(&odd[0][0], 9, 1, &out[0][0]) && out[0][0] == 0x00 && out[0][1] == 0x7f,
           "a ragged row ends in white padding");
}

static lv_obj_t *shape(lv_obj_t *scr, int x, int y, int r, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(scr);
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_border_width(o, r ? 2 : 0, 0);
    lv_obj_set_style_border_color(o, lv_color_black(), 0);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, 60, 40);
    return o;
}

/* What reaches the pack from LVGL: shape edges whole (antialiasing off, patches/lvgl/0009), while a 4 bpp glyph and a
 * translucent fill still arrive grey - counted, so the host tier and the board's log can name them. */
static void check_reductions(lv_display_t *d, lv_obj_t *scr)
{
    expect(!lv_display_get_antialiasing(d), "epd_frame_attach() turns antialiasing off");
    lv_obj_t *round = shape(scr, 100, 100, 12, LV_OPA_COVER);
    lv_refr_now(d);
    expect(greys == 0, "a rounded, bordered box draws whole pixels");
    lv_display_set_antialiasing(d, true);
    lv_obj_invalidate(round);
    lv_refr_now(d);
    expect(greys > 0, "with antialiasing on, the same box has grey edges (the check can fail)");
    lv_display_set_antialiasing(d, false);
    lv_obj_invalidate(round);
    lv_obj_t *veil = shape(scr, 200, 100, 0, LV_OPA_50);
    lv_refr_now(d);
    expect(greys == 60 * 40, "a 50 % fill is 2400 grey pixels, counted");
    lv_obj_delete(veil);
    lv_obj_t *text = lumilang_text_create(scr);
    lumilang_text_set(text, "Clock");
    lv_obj_set_pos(text, 200, 200);
    lv_refr_now(d);
    expect(greys > 0, "a 4 bpp glyph is grey at its edges, counted");
    lv_obj_delete(text);
    lv_obj_delete(round);
    lv_refr_now(d);
}

/* Hazard: no document key sets a letter or line space; a text takes its parent's, a label record none (DEC-264). @req UI-7 */
static void check_text_spacing(lv_obj_t *screen)
{
    enum { LETTER = 3, LINE = 11 };
    static const char lines[] = "two\nlines", document[] =
        "{\"lumilang\":1,\"id\":\"spacing\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"row\",\"children\":["
        "{\"type\":\"label\",\"id\":\"run\",\"text\":\"spaced\"},{\"type\":\"label\",\"text\":\"out\"}]}]}}";
    lv_obj_t *holder = lv_obj_create(screen);
    lv_obj_remove_style_all(holder);
    lv_obj_set_style_text_letter_space(holder, LETTER, 0);
    lv_obj_set_style_text_line_space(holder, LINE, 0);
    lv_obj_t *text = lumilang_text_create(holder);
    lumilang_text_set(text, lines);
    lv_obj_update_layout(holder);
    const lv_font_t *font = lv_obj_get_style_text_font(text, LV_PART_MAIN);
    lv_point_t size, swapped;
    lv_text_get_size(&size, lines, font, LETTER, LINE, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_text_get_size(&swapped, lines, font, LINE, LETTER, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    expect(lv_obj_get_width(text) == size.x && lv_obj_get_height(text) == size.y,
           "a text is as wide as its letter space and as high as its line space make it");
    expect(swapped.x != size.x && swapped.y != size.y, "which the two spaces swapped do not make it (the check can fail)");
    lv_text_get_size(&swapped, lines, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    expect(swapped.x != size.x, "which a text in a plain parent is not (the record check below can fail)");
    lumilang_report_t report;
    lv_area_t area, plain_area;
    bool drawn = lumilang_load_into(holder, document, NULL, &report) == LUMILANG_OK && lumilang_tree_find_debug("run", 3, &area);
    expect(drawn, "a row of plain labels draws each as a label record");
    lv_obj_delete(holder);
    lv_obj_t *plain = lv_obj_create(screen);
    lv_obj_remove_style_all(plain);
    drawn = drawn && lumilang_load_into(plain, document, NULL, &report) == LUMILANG_OK && lumilang_tree_find_debug("run", 3, &plain_area);
    expect(drawn && lv_area_get_width(&area) == lv_area_get_width(&plain_area) && lv_area_get_height(&area) == lv_area_get_height(&plain_area),
           "a label record is as big in a spaced parent as in a plain one: its glyph advances, no letter space");
    lv_obj_delete(plain);
}

/* --- a tri-colour SSD1683: RGB565 drawn by LVGL, three inks, two planes (HW-46, UI-102) --- */
static uint8_t cblack[STRIDE * H], ccolour[STRIDE * H];
static uint32_t cother;
static epd_ink_t cink;

static void cflush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    cother = epd_frame_pack_colour(px, lv_area_get_width(a), lv_area_get_height(a), cink, cblack, ccolour);
    lv_display_flush_ready(d);
}

static lv_obj_t *fill(lv_obj_t *scr, int x, int y, int w, uint32_t rgb)
{
    lv_obj_t *o = lv_obj_create(scr);
    lv_obj_remove_style_all(o);
    lv_obj_set_style_bg_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, 1);
    return o;
}

static void check_colour(void)
{
    expect(EPD_RGB565(0xd8b020) == lv_color_to_u16(lv_color_hex(0xd8b020)) && EPD_RGB565(0xc02020) ==
           lv_color_to_u16(lv_color_hex(0xc02020)), "EPD_RGB565() rounds as LVGL does");
    lv_display_t *d = lv_display_create(W, H);
    size_t bytes = epd_frame_bytes_colour(W, H);
    expect(bytes == W * H * 2, "the colour frame is RGB565: 240000 bytes");
    uint8_t *buf = aligned_alloc(4, (bytes + 3) & ~(size_t) 3);
    epd_frame_attach_colour(d, buf, bytes);
    lv_display_set_flush_cb(d, cflush);
    lv_display_set_default(d);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clean(lv_layer_top());
    lv_obj_clean(lv_layer_sys());
    for (cink = EPD_INK_RED; cink <= EPD_INK_YELLOW; cink++) {
        fill(scr, 0, 0, 8, 0x000000);           /* row 0: black byte, then ... */
        fill(scr, 8, 0, 8, EPD_INK_RGB[cink]);  /* ... a colour byte */
        fill(scr, 16, 0, 8, 0xffffff);
        lv_obj_t *odd = fill(scr, 24, 0, 1, 0x808080);   /* the check can fail: one stray grey */
        lv_obj_invalidate(scr);
        lv_refr_now(d);
        const char *n = cink == EPD_INK_RED ? "red" : "yellow";
        printf("      %s:\n", n);
        expect(cblack[0] == 0x00 && cblack[1] == 0xff && cblack[2] == 0xff, "black plane: black 0, white and the ink 1");
        expect(ccolour[0] == 0x00 && ccolour[1] == (0xff ^ EPD_COLOUR_PLANE_XOR[cink]) && ccolour[2] == EPD_COLOUR_PLANE_XOR[cink] * 0xff,
               "colour plane: the ink is the only coloured byte, polarity from the table");
        expect(cother == 1, "one grey pixel is counted, not rounded quietly");
        expect(cblack[3] == 0x7f || cblack[3] == 0x80 || cblack[3] == 0xff, "and packed as the nearer of white and black");
        lv_obj_delete(odd);
        lv_obj_clean(scr);
    }
    cink = EPD_INK_YELLOW;
    lv_obj_t *round = lv_obj_create(scr);
    lv_obj_remove_style_all(round);
    lv_obj_set_style_bg_color(round, lv_color_hex(EPD_INK_RGB[cink]), 0);
    lv_obj_set_style_bg_opa(round, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(round, 20, 0);
    lv_obj_set_pos(round, 100, 100);
    lv_obj_set_size(round, 90, 90);
    lv_refr_now(d);
    expect(cother == 0, "a rounded colour box has whole-pixel edges: only palette pixels");
    lv_display_set_antialiasing(d, true);
    lv_obj_invalidate(round);
    lv_refr_now(d);
    expect(cother > 0, "with antialiasing on its edge blends the ink with white: counted (the check can fail)");
    lv_display_set_antialiasing(d, false);
    free(buf);
}

/* Every command, its length and its data bytes, folded into one hash: the stream as the bus carries it. */
static uint64_t stream_hash;
static void hash_capture(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    (void) ctx;
    uint64_t h = stream_hash ? stream_hash : 1469598103934665603ULL;
    h = (h ^ (uint64_t) (cmd + 1)) * 1099511628211ULL;
    h = (h ^ n) * 1099511628211ULL;
    for (size_t i = 0; d && i < n; i++)
        h = (h ^ d[i]) * 1099511628211ULL;
    stream_hash = h;
}

/* GOLDEN: this hash of the stream below, computed with components/board_io/include/epd_ssd1683.h as it is on gh/main 529e11a. */
#define GOLDEN_MONO_STREAM 0x52634810fb2e1470ULL

static void mono_frame(uint8_t *f, int k)
{
    for (size_t i = 0; i < STRIDE * H; i++)
        f[i] = (uint8_t) (i * 37 + (i >> 5) + (k > 0 && i / STRIDE > (size_t) k * 20 && i / STRIDE < (size_t) k * 20 + 9 ? k : 0));
}

/* SWRESET, init, a full frame, then eleven more: the partials and the full one after them. `tri` sends each
 * through epd_ssd1683_frame_tri() with a colour plane that holds no colour. */
static uint64_t mono_stream(bool tri)
{
    static uint8_t cur[STRIDE * H], prev[STRIDE * H], none[STRIDE * H];
    epd_ssd1683_t e = {.send = hash_capture, .width = W, .height = H};
    stream_hash = 0;
    epd_ssd1683_swreset(&e);
    epd_ssd1683_init(&e);
    for (int k = 0; k < 12; k++) {
        mono_frame(cur, k);
        bool coloured;
        if (tri)
            epd_ssd1683_frame_tri(&e, cur, none, k ? prev : NULL, &coloured);
        else
            epd_ssd1683_frame(&e, cur, k ? prev : NULL);
        memcpy(prev, cur, sizeof prev);
    }
    return stream_hash;
}

static void check_variant(void)
{
    expect(epd_variant_parse("", true) == EPDV_REPORT && epd_variant_parse(NULL, false) == EPDV_REPORT, "no argument reads the state");
    expect(epd_variant_parse("tricolour", true) == EPDV_TRI && epd_variant_parse("PROVEN", true) == EPDV_PROVEN, "both values on a declaring board");
    expect(epd_variant_parse("tricolour", false) == EPDV_UNDECLARED, "tricolour refused where the board file declares none");
    expect(epd_variant_parse("proven", false) == EPDV_PROVEN, "proven is always allowed: it is the rollback");
    expect(epd_variant_parse("tricolor", true) == EPDV_UNKNOWN && epd_variant_parse("bwr", true) == EPDV_UNKNOWN, "anything else refused");
    int s = 0;
    for (int i = 0; i < EPD_VARIANT_STRIKES - 1; i++)
        s = epd_variant_strike(s, false);
    expect(s == EPD_VARIANT_STRIKES - 1 && epd_variant_strike(s, true) == 0, "strikes count stuck refreshes, a completed one clears them");
    expect(epd_variant_strike(s, false) >= EPD_VARIANT_STRIKES, "the last strike reaches the fallback");
}

static void check_colour_stream(void)
{
    check_variant();
    uint64_t plain = mono_stream(false), tri = mono_stream(true);
    printf("      mono stream hash %016llx\n", (unsigned long long) plain);
    expect(plain == GOLDEN_MONO_STREAM, "the black/white stream equals gh/main's: init, full, ten partials, full");
    expect(tri == GOLDEN_MONO_STREAM, "a tri-colour board's frame with no colour sends that same stream");
    static uint8_t b[STRIDE * H], c[STRIDE * H];
    memset(b, 0xff, sizeof b);
    c[7] = 0x10;
    epd_ssd1683_t e = {.send = capture, .width = W, .height = H, .partials = 3};
    logged = 0;
    bool coloured;
    expect(epd_ssd1683_frame_tri(&e, b, c, b, &coloured) && coloured, "a frame with a colour bit is a full colour frame");
    int k = find(0x24, 0), r = find(0x26, 0);
    expect(k >= 0 && r > k && log_[k].px == b && log_[r].px == c && log_[r].n == STRIDE * H, "0x24 black/white, then 0x26 colour");
    expect(has(0x21, 2, (const uint8_t[]) {0x00, 0x00}) && has(0x22, 1, (const uint8_t[]) {0xf7}) && log_[logged - 1].cmd == 0x20,
           "both RAMs read, a full refresh, the update command last");
    expect(!has(0x3c, 1, NULL) && e.partials == -1, "no init command, and the next frame is full");
}

/* --- @req HW-106: the screen a board without touch is confirmed by, as the NM-EPD-420 draws it --- */
static int ink_at(int x, int y)
{
    return !((wire[y * STRIDE + x / 8] >> (7 - x % 8)) & 1);
}

static int ink_count(int x0, int y0, int x1, int y1)
{
    int count = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            count += ink_at(x, y);
    return count;
}

/* Rows of the box that hold ink: the drawn height of the code, which the font's line height only bounds. */
static int ink_rows(const lv_area_t *area)
{
    int rows = 0;
    for (int y = area->y1; y <= area->y2; y++)
        rows += ink_count(area->x1, y, area->x2 + 1, y + 1) > 0;
    return rows;
}

static lv_obj_t *draw_pattern(lv_display_t *display, confirm_pattern_t *pattern, const confirm_ask_t *ask)
{
    confirm_geometry_t geometry = {.width = W, .height = H, .dpi = 119};   /* 4.2 in diagonal */
    geometry.target = confirm_target_pixels(geometry.dpi, W, H);
    lv_obj_t *root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    confirm_pattern_build(pattern, root, &geometry, ask, true);
    confirm_pattern_seconds(pattern, ask, 45, true);
    lv_obj_update_layout(root);
    lv_refr_now(display);
    return root;
}

#define MARK 16   /* a third of the 10 mm target at 119 dpi, as confirm_pattern.c sizes it */
static int overlaps(const lv_area_t *area, int x, int y, int size)
{
    return area->x1 < x + size && area->x2 >= x && area->y1 < y + size && area->y2 >= y;
}

/* The code: tall enough in one bit, both digits inked, and not the same picture as another code. */
static void check_code(lv_display_t *display, lv_obj_t *root, const confirm_pattern_t *pattern)
{
    lv_area_t code;
    lv_obj_get_coords(pattern->code, &code);
    expect(ink_rows(&code) >= 40, "the code is at least 40 pixel rows tall in one bit");
    int middle = (code.x1 + code.x2) / 2;
    expect(ink_count(code.x1, code.y1, middle, code.y2 + 1) > 40 && ink_count(middle, code.y1, code.x2 + 1, code.y2 + 1) > 40,
           "and both digits carry ink");
    static uint8_t first[sizeof wire];
    memcpy(first, wire, sizeof wire);
    lumilang_text_set(pattern->code, "74");
    lv_obj_update_layout(root);
    lv_refr_now(display);
    expect(memcmp(first, wire, sizeof wire) != 0, "another code is another picture (the check can fail)");
}

/* Eight steps, black to white: each lighter than the one before, the first solid and the last empty. */
static void check_strip(const confirm_pattern_t *pattern)
{
    lv_area_t strip;
    lv_obj_get_coords(pattern->strip, &strip);
    int cell = lv_area_get_width(&strip) / 8, previous = 1 << 30, lighter = 0, height = lv_area_get_height(&strip);
    for (int step = 0; step < 8; step++) {
        int dark = ink_count(strip.x1 + step * cell, strip.y1, strip.x1 + (step + 1) * cell, strip.y2 + 1);
        lighter += dark < previous;
        previous = dark;
        if (step == 0)
            expect(dark == cell * height, "the first step is solid black");
    }
    expect(lighter == 8 && previous == 0, "the strip has eight steps, each lighter than the last, the last white");
}

static void check_lines_clear(const confirm_pattern_t *pattern)
{
    int clear = 1;
    const lv_obj_t *lines[] = {pattern->hint, pattern->code, pattern->countdown, pattern->strip};
    for (size_t line = 0; line < sizeof lines / sizeof lines[0]; line++) {
        lv_area_t box;
        lv_obj_get_coords((lv_obj_t *) lines[line], &box);
        clear &= box.x1 >= 0 && box.x2 < W && box.y1 >= 0 && box.y2 < H &&
                 !overlaps(&box, 0, 0, MARK) && !overlaps(&box, W - MARK, 0, MARK) &&
                 !overlaps(&box, 0, H - MARK, MARK) && !overlaps(&box, W - MARK, H - MARK, MARK);
    }
    expect(clear, "no line runs off the glass or over a corner mark");
}

/* The same screen on other glass: every line inside it (inside the circle when round), none over a corner mark. */
static void check_other_glass(void)
{
    static const confirm_geometry_t GLASS[] = {
        {.width = 240, .height = 240, .dpi = 167, .round = true}, {.width = 320, .height = 240, .dpi = 167},
        {.width = 480, .height = 480, .dpi = 160}, {.width = 800, .height = 480, .dpi = 217},
    };
    static const confirm_input_t INPUTS[] = {CONFIRM_DIGITS, CONFIRM_KEYS};
    int inside = 1;
    for (size_t glass = 0; glass < sizeof GLASS / sizeof GLASS[0]; glass++) {
        for (size_t input = 0; input < sizeof INPUTS / sizeof INPUTS[0]; input++) {
            confirm_geometry_t geometry = GLASS[glass];
            geometry.target = confirm_target_pixels(geometry.dpi, geometry.width, geometry.height);
            confirm_ask_t ask = {.input = INPUTS[input], .state = CONFIRM_ASKING, .digits = "47"};
            confirm_pattern_t pattern;
            lv_obj_t *root = lv_obj_create(lv_layer_top());
            lv_obj_remove_style_all(root);
            lv_obj_set_size(root, geometry.width, geometry.height);
            confirm_pattern_build(&pattern, root, &geometry, &ask, false);
            lv_obj_update_layout(root);
            lv_obj_t *lines[] = {pattern.hint, pattern.code, pattern.countdown, pattern.strip};
            for (size_t line = 0; line < sizeof lines / sizeof lines[0]; line++) {
                lv_area_t box;
                lv_obj_get_coords(lines[line], &box);
                int centre_x = geometry.width / 2, centre_y = geometry.height / 2, radius = centre_x;
                int corners_in = 1;
                for (int corner = 0; corner < 4; corner++) {
                    int x = corner & 1 ? box.x2 : box.x1, y = corner & 2 ? box.y2 : box.y1;
                    corners_in &= !geometry.round || (x - centre_x) * (x - centre_x) + (y - centre_y) * (y - centre_y) <= radius * radius;
                }
                inside &= corners_in && box.x1 >= 0 && box.x2 < geometry.width && box.y1 >= 0 && box.y2 < geometry.height;
            }
            lv_obj_delete(root);
        }
    }
    expect(inside, "on round, wide and large glass every line of the code screen is inside it");
}

static void check_confirm_pattern(lv_display_t *display)
{
    setenv("LUMILANG_THEME_DISPLAY", "mono", 1);
    lumilang_theme_init();
    confirm_ask_t ask = {.input = CONFIRM_DIGITS, .state = CONFIRM_ASKING, .digits = "47"};
    confirm_pattern_t pattern;
    lv_obj_t *root = draw_pattern(display, &pattern, &ask);
    expect(greys == 0, "the confirmation screen is black and white");
    expect(ink_at(0, 0) && ink_at(W - 1, 0) && ink_at(0, H - 1) && ink_at(W - 1, H - 1), "a mark in each of the four corners");
    expect(!strcmp(lumilang_text_get(pattern.countdown), "E-paper refreshes slowly: wait up to 15 s."),
           "it asks for patience, with no seconds counted");
    check_strip(&pattern);
    check_lines_clear(&pattern);
    check_code(display, root, &pattern);
    lv_obj_delete(root);
    check_other_glass();
    lv_refr_now(display);
}

int main(void)
{
    lv_init();
    check_pack();
    lv_display_t *d = lv_display_create(W, H);
    size_t bytes = epd_frame_bytes(W, H);
    expect(bytes == W * H && epd_frame_packed_bytes(W, H) == sizeof wire, "the 400x300 frame: 120000 bytes of L8, 15000 packed");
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
    expect(greys == 0, "the frame is black and white");
    expect(wire[0] == 0x00 && wire[1] == 0xff, "the first byte on the wire is the top-left 8 pixels");
    expect(wire[sizeof wire - 1] == 0x00, "the last byte on the wire is the bottom-right 8 pixels");
    size_t odd = 1;
    while (odd < sizeof wire - 1 && wire[odd] == 0xff)
        odd++;
    if (odd < sizeof wire - 1)
        printf("  byte %zu (row %zu) is %02x\n", odd, odd / STRIDE, wire[odd]);
    expect(odd == sizeof wire - 1, "every other byte is white: no shift");

    check_stream(wire);
    check_reductions(d, scr);
    check_confirm_pattern(d);
    check_uc8179();
    check_colour_stream();
    check_colour();
    check_text_spacing(scr);   /* last: a document loaded sets the theme up for every screen after it */
    free(buf);
    printf("%s\n", failures ? "FAIL" : "ok    test_epd_frame");
    return failures != 0;
}
