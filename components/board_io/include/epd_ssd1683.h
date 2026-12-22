/* @req HW-23 @req HW-46 @req HW-205. SSD1683 black/white e-paper (400x300 on nm-epd-420) and SSD1677 (800x480, reTerminal Sticky):
 * the command stream, portable so host tests check it; epd_panel.c sends it and waits on BUSY. Commands: Solomon's SSD1683
 * datasheet; the SSD168x subset matches Espressif's esp_lcd_ssd1681 (Apache-2.0). SSD1677 differences from Seeed's
 * seeed_epaper2 ssd1677.c (MIT, reterminal-sticky-playground-registry @5f902482): soft start 0x0C, 0x01's third byte,
 * two-byte x in pixels, no red-RAM bypass. Written here; no GPL source (GxEPD2, Meshtastic) was copied. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A full refresh clears partial-refresh ghosting; ten partials between, the limit Meshtastic ships for this board. */
#define EPD_PARTIALS_PER_FULL 10

/* 0x22 Display Update Control 2: the steps 0x20 runs, in order. */
#define EPD_UPD_CLK_ON 0x80
#define EPD_UPD_ANALOG_ON 0x40
#define EPD_UPD_LOAD_TEMP 0x20
#define EPD_UPD_LOAD_LUT 0x10
#define EPD_UPD_MODE_2 0x08  /* differential: old image from RAM 0x26 */
#define EPD_UPD_DISPLAY 0x04
#define EPD_UPD_ANALOG_OFF 0x02
#define EPD_UPD_CLK_OFF 0x01
#define EPD_UPD_FULL (EPD_UPD_CLK_ON | EPD_UPD_ANALOG_ON | EPD_UPD_LOAD_TEMP | EPD_UPD_LOAD_LUT | EPD_UPD_DISPLAY \
                      | EPD_UPD_ANALOG_OFF | EPD_UPD_CLK_OFF)
#define EPD_UPD_PARTIAL (EPD_UPD_CLK_ON | EPD_UPD_ANALOG_ON | EPD_UPD_LOAD_TEMP | EPD_UPD_LOAD_LUT | EPD_UPD_MODE_2 \
                         | EPD_UPD_DISPLAY)
#define EPD_UPD_POWER_OFF (EPD_UPD_CLK_ON | EPD_UPD_ANALOG_OFF | EPD_UPD_CLK_OFF)
/* 0x21 Display Update Control 1, byte A: high nibble is RAM 0x26's option, 0x4 = bypass as 0. */
#define EPD_RED_RAM_BYPASS 0x40

typedef void (*epd_send_fn)(void *ctx, int cmd, const uint8_t *data, size_t len);

/* 0 in an image without the SSD1677 row, so none of its branches are built; the host keeps them. */
#ifndef EPD_WITH_SSD1677
#define EPD_WITH_SSD1677 1
#endif

typedef struct {
    epd_send_fn send;
    void *ctx;
    int width, height;
    int partials; /* since the last full refresh; -1 until the controller holds a known image */
#if EPD_WITH_SSD1677
    bool ssd1677; /* the SSD1677's addressing and start values */
#endif
} epd_ssd1683_t;

static inline bool epd_wide(const epd_ssd1683_t *stream)
{
#if EPD_WITH_SSD1677
    return stream->ssd1677;
#else
    (void) stream;
    return false;
#endif
}

static inline void epd_ssd1683_set_wide(epd_ssd1683_t *stream, bool ssd1677)
{
#if EPD_WITH_SSD1677
    stream->ssd1677 = ssd1677;
#else
    (void) stream;
    (void) ssd1677;
#endif
}

static inline void epd_cmd(const epd_ssd1683_t *e, int cmd, const uint8_t *d, size_t n)
{
    e->send(e->ctx, cmd, d, n);
}

/* SWRESET; the controller ignores commands until BUSY falls. Its RAM is unknown afterwards: the next frame is full. */
static inline void epd_ssd1683_swreset(epd_ssd1683_t *e)
{
    epd_cmd(e, 0x12, NULL, 0);
    e->partials = -1;
}

static inline void epd_ssd1683_init(const epd_ssd1683_t *e)
{
    uint8_t driver_output[3] = {(uint8_t) ((e->height - 1) & 0xff), (uint8_t) ((e->height - 1) >> 8), epd_wide(e) ? 0x02 : 0x00};
    epd_cmd(e, 0x01, driver_output, 3);                          /* driver output: every gate line, not SSD1681's 200 */
    epd_cmd(e, 0x3c, (const uint8_t[]) {0x01}, 1);     /* border follows white */
    epd_cmd(e, 0x18, (const uint8_t[]) {0x80}, 1);     /* internal temperature sensor */
    if (epd_wide(e)) {
        epd_cmd(e, 0x0c, (const uint8_t[]) {0xae, 0xc7, 0xc3, 0xc0, 0x80}, 5);   /* booster soft start, Seeed's values */
    }
}

static inline void epd_ssd1683_window(const epd_ssd1683_t *e)
{
    uint8_t ys = (uint8_t) ((e->height - 1) & 0xff), yh = (uint8_t) ((e->height - 1) >> 8);
    epd_cmd(e, 0x11, (const uint8_t[]) {0x03}, 1);     /* x then y increasing */
    if (epd_wide(e)) {   /* x in pixels, two bytes each end */
        epd_cmd(e, 0x44, (const uint8_t[]) {0x00, 0x00, (uint8_t) ((e->width - 1) & 0xff), (uint8_t) ((e->width - 1) >> 8)}, 4);
    } else {
        epd_cmd(e, 0x44, (const uint8_t[]) {0x00, (uint8_t) ((e->width - 1) / 8)}, 2);
    }
    epd_cmd(e, 0x45, (const uint8_t[]) {0x00, 0x00, ys, yh}, 4);
}

/* The address counter is shared by both RAMs, so each write starts from the window's origin again. */
static inline void epd_ssd1683_ram(const epd_ssd1683_t *e, int ram, const uint8_t *px)
{
    if (epd_wide(e)) {
        epd_cmd(e, 0x4e, (const uint8_t[]) {0x00, 0x00}, 2);
    } else {
        epd_cmd(e, 0x4e, (const uint8_t[]) {0x00}, 1);
    }
    epd_cmd(e, 0x4f, (const uint8_t[]) {0x00, 0x00}, 2);
    epd_cmd(e, ram, px, (size_t) e->width / 8 * (size_t) e->height);
}

/* One whole frame, 1 = white, rows top to bottom. `shown` is what the glass holds now, or NULL when unknown,
 * which forces a full refresh. Ends with the update command: arm the BUSY wait before calling. Returns true
 * for a full refresh. */
static inline bool epd_ssd1683_frame(epd_ssd1683_t *e, const uint8_t *frame, const uint8_t *shown)
{
    bool full = !shown || e->partials < 0 || e->partials >= EPD_PARTIALS_PER_FULL;
    epd_ssd1683_window(e);
    if (full) {
        epd_ssd1683_ram(e, 0x24, frame);
        epd_ssd1683_ram(e, 0x26, frame);               /* the base the next partial compares against */
        epd_cmd(e, 0x21, (const uint8_t[]) {epd_wide(e) ? 0x00 : EPD_RED_RAM_BYPASS, 0x00}, 2); /* B/W panel: no red plane */
        epd_cmd(e, 0x22, (const uint8_t[]) {EPD_UPD_FULL}, 1);
        e->partials = 0;
    } else {
        epd_ssd1683_ram(e, 0x26, shown);
        epd_ssd1683_ram(e, 0x24, frame);
        epd_cmd(e, 0x21, (const uint8_t[]) {0x00, 0x00}, 2);
        epd_cmd(e, 0x22, (const uint8_t[]) {EPD_UPD_PARTIAL}, 1); /* analog stays on */
        e->partials++;
    }
    epd_cmd(e, 0x20, NULL, 0);
    return full;
}

/* UNCONFIRMED on glass (HW-46). A tri-colour module's frame with colour in it: black plane to RAM 0x24, colour plane
 * to RAM 0x26 (1 = coloured, per GxEPD2's GDEY042Z98), both RAMs read, full refresh. Init, border and the
 * black/white commands are the proven ones; this only adds the 0x21 option and a plane. The glass then holds an
 * image RAM 0x26 does not describe, so the next frame is full. Ends with the update command. */
static inline void epd_ssd1683_frame_colour(epd_ssd1683_t *e, const uint8_t *black, const uint8_t *colour)
{
    epd_ssd1683_window(e);
    epd_ssd1683_ram(e, 0x24, black);
    epd_ssd1683_ram(e, 0x26, colour);
    epd_cmd(e, 0x21, (const uint8_t[]) {0x00, 0x00}, 2);
    epd_cmd(e, 0x22, (const uint8_t[]) {EPD_UPD_FULL}, 1);
    epd_cmd(e, 0x20, NULL, 0);
    e->partials = -1;
}

/* A tri-colour board's frame: no colour pixel in `colour` means exactly epd_ssd1683_frame(), command for command.
 * Returns true for a full refresh; `*coloured` says the colour path went out. */
static inline bool epd_ssd1683_frame_tri(epd_ssd1683_t *e, const uint8_t *black, const uint8_t *colour,
                                         const uint8_t *shown, bool *coloured)
{
    size_t n = (size_t) e->width / 8 * (size_t) e->height;
    size_t i = 0;
    while (i < n && !colour[i])
        i++;
    *coloured = i < n;
    if (!*coloured)
        return epd_ssd1683_frame(e, black, shown);
    epd_ssd1683_frame_colour(e, black, colour);
    return true;
}

/* A partial refresh leaves the analog supply on; this turns it off. BUSY falls when done. */
static inline void epd_ssd1683_power_off(const epd_ssd1683_t *e)
{
    epd_cmd(e, 0x22, (const uint8_t[]) {EPD_UPD_POWER_OFF}, 1);
    epd_cmd(e, 0x20, NULL, 0);
}

/* Deep sleep, after power-off: RAM is lost, so waking needs a hardware reset, SWRESET and init. */
static inline void epd_ssd1683_sleep(epd_ssd1683_t *e)
{
    epd_cmd(e, 0x10, (const uint8_t[]) {0x01}, 1);
    e->partials = -1;
}
