/* @req HW-23. UC8179 black/white e-paper (GDEY075T7, 800x480 on trmnl-og-75): the command stream, portable so
 * panel/test/test_epd_uc8179.c checks it on the host; epd_panel.c sends it over esp_lcd and waits on BUSY_N.
 * Commands and bit fields: UltraChip UC8179c datasheet C0.6 (Good Display's copy), sections R00h-RE5h. The KW-mode
 * start values (PWR 07 07 3F 3F, TRES, DUSPI 00, TCON 22) agree with Adafruit_EPD's Adafruit_UC8179 (MIT).
 * Written here; no GPL source (TRMNL firmware, bb_epaper, GxEPD2) was copied - they supplied facts only. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Same shape as epd_ssd1683.h's send: cmd -1 continues the previous data phase; EPD_UC_WAIT blocks until idle. */
typedef void (*epd_uc8179_send_fn)(void *ctx, int cmd, const uint8_t *data, size_t len);
#define EPD_UC_WAIT 0x100

/* Full refresh every this many partials: the forced-temperature partial LUT ghosts, a full one clears it. */
#define EPD_UC_PARTIALS_PER_FULL 10

#define UC_PSR 0x00
#define UC_PWR 0x01
#define UC_POF 0x02
#define UC_PON 0x04
#define UC_DSLP 0x07
#define UC_DTM1 0x10   /* KW mode: OLD data */
#define UC_DRF 0x12
#define UC_DTM2 0x13   /* KW mode: NEW data */
#define UC_DUSPI 0x15
#define UC_CDI 0x50
#define UC_TCON 0x60
#define UC_TRES 0x61
#define UC_PTL 0x90
#define UC_PTIN 0x91
#define UC_PTOUT 0x92
#define UC_CCSET 0xe0
#define UC_TSSET 0xe5

/* R00h: LUT from OTP (REG=0), KW mode, scan up, shift right, booster on, no soft reset. */
#define UC_PSR_KW_OTP 0x1f
/* R50h: border LUTKW (white) under DDX[0]=1, N2OCP off, DDX=01 so a 1 bit is white - LVGL I1's own sense. */
#define UC_CDI_BORDER_WHITE_DDX01 0x21
#define UC_CDI_INTERVAL_10 0x07
/* RE0h TSFIX: temperature from RE5h, not the sensor; RE5h 0x6E (110) picks the OTP's partial waveform. */
#define UC_CCSET_TSFIX 0x02
#define UC_TS_PARTIAL 0x6e
#define UC_DSLP_CHECK 0xa5

typedef struct {
    epd_uc8179_send_fn send;
    void *ctx;
    int width, height;
    int partials;  /* since the last full refresh; -1 until the glass holds a known image */
    bool partial;  /* the refresh in flight is a partial one: PTOUT follows it */
} epd_uc8179_t;

/* Byte columns bx0..bx1 and rows y0..y1, inclusive: where two frames differ. */
typedef struct {
    int bx0, bx1, y0, y1;
} epd_uc_win_t;

static inline void uc_cmd(const epd_uc8179_t *e, int cmd, const uint8_t *d, size_t n)
{
    e->send(e->ctx, cmd, d, n);
}

/* The smallest byte-aligned rectangle holding every changed pixel; false when nothing changed. */
static inline bool epd_uc8179_diff(const uint8_t *a, const uint8_t *b, int width, int height, epd_uc_win_t *w)
{
    int stride = width / 8;
    *w = (epd_uc_win_t) {.bx0 = stride, .bx1 = -1, .y0 = height, .y1 = -1};
    for (int y = 0; y < height; y++) {
        const uint8_t *ra = a + (size_t) y * stride, *rb = b + (size_t) y * stride;
        int x0 = 0, x1 = stride - 1;
        while (x0 < stride && ra[x0] == rb[x0])
            x0++;
        if (x0 == stride)
            continue;
        while (ra[x1] == rb[x1])
            x1--;
        w->bx0 = x0 < w->bx0 ? x0 : w->bx0;
        w->bx1 = x1 > w->bx1 ? x1 : w->bx1;
        w->y0 = y < w->y0 ? y : w->y0;
        w->y1 = y;
    }
    return w->y1 >= 0;
}

/* After a hardware reset: the controller's registers are at their defaults and its RAM is unknown. */
static inline void epd_uc8179_init(const epd_uc8179_t *e)
{
    uc_cmd(e, UC_PWR, (const uint8_t[]) {0x07, 0x07, 0x3f, 0x3f}, 4); /* internal VSR/VS/VG; VGH/VGL 20 V; VDH/VDL 15 V */
    uc_cmd(e, UC_PSR, (const uint8_t[]) {UC_PSR_KW_OTP}, 1);
    uc_cmd(e, UC_TRES, (const uint8_t[]) {(uint8_t) (e->width >> 8), (uint8_t) (e->width & 0xff),
                                         (uint8_t) (e->height >> 8), (uint8_t) (e->height & 0xff)}, 4);
    uc_cmd(e, UC_DUSPI, (const uint8_t[]) {0x00}, 1);                 /* single SPI */
    uc_cmd(e, UC_CDI, (const uint8_t[]) {UC_CDI_BORDER_WHITE_DDX01, UC_CDI_INTERVAL_10}, 2);
    uc_cmd(e, UC_TCON, (const uint8_t[]) {0x22}, 1);                  /* datasheet default non-overlap */
}

/* A RAM plane's rows y0..y1 of byte columns bx0..bx1, as one data phase. */
static inline void uc_plane(const epd_uc8179_t *e, int cmd, const uint8_t *px, const epd_uc_win_t *w)
{
    int stride = e->width / 8;
    size_t n = (size_t) (w->bx1 - w->bx0 + 1);
    uc_cmd(e, cmd, NULL, 0);
    for (int y = w->y0; y <= w->y1; y++)
        uc_cmd(e, -1, px + (size_t) y * stride + w->bx0, n);
}

/* One whole frame, 1 = white, rows top to bottom. `shown` is what the glass holds now, or NULL when unknown,
 * which forces a full refresh. Ends with DRF: arm the BUSY_N wait before calling. Returns false when the
 * frame equals `shown` and nothing was sent. `*full` says which refresh went out. */
static inline bool epd_uc8179_frame(epd_uc8179_t *e, const uint8_t *frame, const uint8_t *shown, bool *full)
{
    epd_uc_win_t all = {0, e->width / 8 - 1, 0, e->height - 1}, w = all;
    *full = !shown || e->partials < 0 || e->partials >= EPD_UC_PARTIALS_PER_FULL;
    if (!*full && !epd_uc8179_diff(shown, frame, e->width, e->height, &w))
        return false;
    /* PON senses the temperature once (R04h), so the waveform choice goes first. */
    uc_cmd(e, UC_CCSET, (const uint8_t[]) {*full ? 0x00 : UC_CCSET_TSFIX}, 1);
    if (!*full)
        uc_cmd(e, UC_TSSET, (const uint8_t[]) {UC_TS_PARTIAL}, 1);
    uc_cmd(e, UC_PON, NULL, 0);
    uc_cmd(e, EPD_UC_WAIT, NULL, 0);
    e->partial = !*full;
    if (*full) {
        uc_plane(e, UC_DTM1, frame, &all);  /* OLD = NEW: the base the next partial compares against */
        uc_plane(e, UC_DTM2, frame, &all);
        e->partials = 0;
    } else {
        uint16_t x0 = (uint16_t) (w.bx0 * 8), x1 = (uint16_t) (w.bx1 * 8 + 7);
        uc_cmd(e, UC_PTIN, NULL, 0);
        uc_cmd(e, UC_PTL, (const uint8_t[]) {(uint8_t) (x0 >> 8), (uint8_t) (x0 & 0xf8), (uint8_t) (x1 >> 8),
                                             (uint8_t) (x1 & 0xff), (uint8_t) (w.y0 >> 8), (uint8_t) (w.y0 & 0xff),
                                             (uint8_t) (w.y1 >> 8), (uint8_t) (w.y1 & 0xff), 0x01}, 9);
        uc_plane(e, UC_DTM1, shown, &w);
        uc_plane(e, UC_DTM2, frame, &w);
        e->partials++;
    }
    uc_cmd(e, UC_DRF, NULL, 0);
    return true;
}

/* Once BUSY_N is high again: leave partial mode and switch the drivers off. Registers and RAM survive POF. */
static inline void epd_uc8179_rest(epd_uc8179_t *e)
{
    if (e->partial)
        uc_cmd(e, UC_PTOUT, NULL, 0);
    e->partial = false;
    uc_cmd(e, UC_POF, NULL, 0);
}

/* Deep sleep: RAM is lost, so waking needs a hardware reset and init, and the next frame is full. */
static inline void epd_uc8179_sleep(epd_uc8179_t *e)
{
    uc_cmd(e, UC_POF, NULL, 0);
    uc_cmd(e, EPD_UC_WAIT, NULL, 0);
    uc_cmd(e, UC_DSLP, (const uint8_t[]) {UC_DSLP_CHECK}, 1);
    e->partials = -1;
}
