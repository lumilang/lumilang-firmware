/* @req HW-23 @req HW-207. UC8179 e-paper (GDEY075T7, 800x480 on trmnl-og-75): the command stream, portable so
 * panel/test/test_epd_frame.c and components/board_io/test/test_board_io_epd.c check it on the host; epd_panel.c sends it
 * over esp_lcd and waits on BUSY_N. Commands and bit fields: UltraChip UC8179c datasheet C0.6 (Good Display's copy), sections
 * R00h-RE5h. The KW-mode start values (PWR 07 07 3F 3F, TRES, DUSPI 00, TCON 22) agree with Adafruit_EPD's Adafruit_UC8179
 * (MIT). The four-grey values are Seeed_GFX's (NOTICE). No GPL source (TRMNL firmware, bb_epaper, GxEPD2) was copied. */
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
#define UC_BTST 0x06
#define UC_DSLP 0x07
#define UC_DTM1 0x10   /* KW mode: OLD data */
#define UC_DRF 0x12
#define UC_DTM2 0x13   /* KW mode: NEW data */
#define UC_DUSPI 0x15
#define UC_LUTC 0x20   /* then LUTWW 0x21, LUTKW 0x22, LUTWK 0x23, LUTKK 0x24 */
#define UC_PLL 0x30
#define UC_CDI 0x50
#define UC_EVS 0x52
#define UC_TCON 0x60
#define UC_TRES 0x61
#define UC_VDCS 0x82
#define UC_PTL 0x90
#define UC_PTIN 0x91
#define UC_PTOUT 0x92
#define UC_CCSET 0xe0
#define UC_PWS 0xe3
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

/* @req HW-207. Four greys from register LUTs: Seeed_GFX's reTerminal E1001 set (TFT_eSPI's licence, NOTICE; TFT_Drivers/UC8179_Defines.h @0dfdd713,
 * LUT_*_GRAY, CMD_USER_GRAY, EPD_INIT_GRAY's register branch). A pixel's level 0 (black) to 3 (white) is split across the
 * two RAMs: its low bit to DTM1, its high bit to DTM2, as that driver's EPD_PUSH_NEW_GRAY_COLORS does. Unseen on glass. */
#define UC_GREY_LUT_BYTES 42   /* KW mode reads 7 of a LUT's 10 groups of 6 (UC8179c C0.6, R20h) */
#define UC_PSR_KW_REGISTER 0x3f   /* R00h: LUT from the registers below, else as UC_PSR_KW_OTP */
/* R50h as the vendor's update sends it last: border Hi-Z, N2OCP on, DDX=01. */
#define UC_CDI_GREY 0xa9

static const uint8_t UC_GREY_LUTS[5][UC_GREY_LUT_BYTES] = {
    {0x00, 0x00, 0x06, 0x08, 0x07, 0x01, 0x00, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x00, 0x03, 0x03, 0x00, 0x00, 0x03,
     0x00, 0x05, 0x09, 0x06, 0x06, 0x01, 0x00, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x00, 0x0a, 0x11, 0x06, 0x07, 0x01,
     0x00, 0x02, 0x01, 0x02, 0x01, 0x01},
    {0x15, 0x00, 0x06, 0x08, 0x07, 0x01, 0x54, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03,
     0x2a, 0x05, 0x09, 0x06, 0x06, 0x01, 0xaa, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x00, 0x0a, 0x11, 0x06, 0x07, 0x01,
     0x28, 0x02, 0x01, 0x02, 0x01, 0x01},
    {0x2a, 0x00, 0x06, 0x08, 0x07, 0x01, 0x59, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03,
     0x5a, 0x05, 0x09, 0x06, 0x06, 0x01, 0xa8, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x45, 0x0a, 0x11, 0x06, 0x07, 0x01,
     0xa8, 0x02, 0x01, 0x02, 0x01, 0x01},
    {0x16, 0x00, 0x06, 0x08, 0x07, 0x01, 0xa0, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03,
     0x99, 0x05, 0x09, 0x06, 0x06, 0x01, 0xa0, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x40, 0x0a, 0x11, 0x06, 0x07, 0x01,
     0x20, 0x02, 0x01, 0x02, 0x01, 0x01},
    {0x26, 0x00, 0x06, 0x08, 0x07, 0x01, 0x6a, 0x06, 0x0a, 0x0b, 0x0a, 0x01, 0x90, 0x03, 0x03, 0x00, 0x00, 0x03,
     0x65, 0x05, 0x09, 0x06, 0x06, 0x01, 0x50, 0x02, 0x02, 0x0a, 0x0a, 0x01, 0x10, 0x0a, 0x11, 0x06, 0x07, 0x01,
     0x10, 0x02, 0x01, 0x02, 0x01, 0x01},
};

/* After a hardware reset, in place of epd_uc8179_init: every register the grey waveform needs. PON waits for the frame. */
static inline void epd_uc8179_grey_init(const epd_uc8179_t *sequence)
{
    uc_cmd(sequence, UC_PWR, (const uint8_t[]) {0x07, 0x17, 0x3f, 0x3f, 0x07}, 5);  /* VGH/VGL 20 V, VDH/VDL 15 V, VDHR 3.8 V */
    uc_cmd(sequence, UC_PLL, (const uint8_t[]) {0x06}, 1);                          /* 50 Hz frames */
    uc_cmd(sequence, UC_VDCS, (const uint8_t[]) {0x12}, 1);                         /* VCOM_DC -1.0 V */
    uc_cmd(sequence, UC_BTST, (const uint8_t[]) {0x27, 0x27, 0x28, 0x17}, 4);
    uc_cmd(sequence, UC_PSR, (const uint8_t[]) {UC_PSR_KW_REGISTER}, 1);
    uc_cmd(sequence, UC_PWS, (const uint8_t[]) {0x88}, 1);
    uc_cmd(sequence, UC_CDI, (const uint8_t[]) {0x10, UC_CDI_INTERVAL_10}, 2);
    uc_cmd(sequence, UC_EVS, (const uint8_t[]) {0x00}, 1);
    uc_cmd(sequence, UC_TRES, (const uint8_t[]) {(uint8_t) (sequence->width >> 8), (uint8_t) (sequence->width & 0xff),
                                                (uint8_t) (sequence->height >> 8), (uint8_t) (sequence->height & 0xff)}, 4);
    for (int table_index = 0; table_index < 5; table_index++)
        uc_cmd(sequence, UC_LUTC + table_index, UC_GREY_LUTS[table_index], UC_GREY_LUT_BYTES);
}

/* One whole grey frame: `low` and `high` are planes of rows of width / 8 bytes, MSB first, as epd_uc8179_grey_planes()
 * makes them. Always a full refresh; ends with DRF, so arm the BUSY_N wait before calling. */
static inline void epd_uc8179_frame_grey(epd_uc8179_t *sequence, const uint8_t *low, const uint8_t *high)
{
    epd_uc_win_t all = {0, sequence->width / 8 - 1, 0, sequence->height - 1};
    uc_cmd(sequence, UC_PON, NULL, 0);
    uc_cmd(sequence, EPD_UC_WAIT, NULL, 0);
    uc_cmd(sequence, UC_CDI, (const uint8_t[]) {UC_CDI_GREY, UC_CDI_INTERVAL_10}, 2);
    uc_plane(sequence, UC_DTM1, low, &all);
    uc_plane(sequence, UC_DTM2, high, &all);
    uc_cmd(sequence, UC_DRF, NULL, 0);
    sequence->partial = false;
    sequence->partials = -1;
}

/* An L8 frame (rows `stride` bytes apart, 0 black) to the two planes, each pixel at the nearest of 0, 85, 170 and 255. */
static inline void epd_uc8179_grey_planes(const uint8_t *luminance, int width, int height, size_t stride, uint8_t *low, uint8_t *high)
{
    for (int y = 0; y < height; y++) {
        const uint8_t *row = luminance + (size_t) y * stride;
        for (int x = 0; x < width; x += 8) {
            uint8_t low_byte = 0, high_byte = 0;
            for (int bit = 0; bit < 8; bit++) {
                int level = x + bit < width ? (row[x + bit] + 42) / 85 : 3;   /* past the edge: white */
                low_byte = (uint8_t) (low_byte << 1 | (level & 1));
                high_byte = (uint8_t) (high_byte << 1 | level >> 1);
            }
            *low++ = low_byte;
            *high++ = high_byte;
        }
    }
}
