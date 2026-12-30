/* @req HW-228. JD79676 four-colour (black, white, yellow, red) e-paper at two bits a pixel (GDEY0213F51, 2.13" on the Seeed EE05):
 * the command stream, portable so components/board_io/test/test_board_io_epd.c checks it on the host; epd_panel.c sends it over
 * esp_lcd and waits on BUSY_N. Start values: Seeed_GFX2's Driver_JD79676 (MIT, @003737e5), byte for byte, see NOTICE; code written here. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "epd_uc8179.h"   /* its UltraChip-style command set: the stream is an epd_uc8179_t, its partial fields unused */

/* The two bits of a pixel, the first pixel in a byte's top bits. */
enum { EPD_FOUR_BLACK = 0, EPD_FOUR_WHITE = 1, EPD_FOUR_YELLOW = 2, EPD_FOUR_RED = 3 };
/* Four white pixels: one byte of a blank frame. */
#define EPD_FOUR_WHITE_BYTE 0x55

/* What one frame takes on the wire. */
static inline size_t epd_jd79676_frame_bytes(int width, int height)
{
    return (size_t) width / 4 * (size_t) height;
}

/* After a hardware reset (20 ms low, 20 ms high) and BUSY_N idle. Every value Seeed's reference sends; the final PON goes with
 * each frame instead, so the drivers are on only while a refresh needs them. */
static inline void epd_jd79676_init(const epd_uc8179_t *stream)
{
    uc_cmd(stream, 0x4d, (const uint8_t[]) {0x78}, 1);
    uc_cmd(stream, UC_PSR, (const uint8_t[]) {0x0f, 0x29}, 2);   /* rotation 0: the first byte Seeed's setRotation(0) sends again */
    uc_cmd(stream, UC_PWR, (const uint8_t[]) {0x07}, 1);
    uc_cmd(stream, 0x03, (const uint8_t[]) {0x10, 0x54, 0x44}, 3);   /* power-off sequence */
    uc_cmd(stream, 0x06, (const uint8_t[]) {0x0f, 0x0a, 0x2f, 0x25, 0x22, 0x2e, 0x21}, 7);   /* booster soft start */
    uc_cmd(stream, UC_CDI, (const uint8_t[]) {0x37}, 1);
    uc_cmd(stream, UC_TCON, (const uint8_t[]) {0x02, 0x02}, 2);
    uc_cmd(stream, UC_TRES, (const uint8_t[]) {(uint8_t) (stream->width >> 8), (uint8_t) (stream->width & 0xff),
                                         (uint8_t) (stream->height >> 8), (uint8_t) (stream->height & 0xff)}, 4);
    uc_cmd(stream, 0xe7, (const uint8_t[]) {0x1c}, 1);
    uc_cmd(stream, 0xe3, (const uint8_t[]) {0x22}, 1);
    uc_cmd(stream, 0xb4, (const uint8_t[]) {0xd0}, 1);
    uc_cmd(stream, 0xb5, (const uint8_t[]) {0x03}, 1);
    uc_cmd(stream, 0xe9, (const uint8_t[]) {0x01}, 1);
    uc_cmd(stream, 0x30, (const uint8_t[]) {0x08}, 1);
}

/* One whole frame of two-bit pixels, rows top to bottom, always a full refresh: the panel has no partial waveform. Ends with
 * DRF: arm the BUSY_N wait before calling, then epd_jd79676_rest once it is idle. */
static inline void epd_jd79676_frame(const epd_uc8179_t *stream, const uint8_t *frame)
{
    uc_cmd(stream, UC_PON, NULL, 0);
    uc_cmd(stream, EPD_UC_WAIT, NULL, 0);
    uc_cmd(stream, UC_DTM1, frame, epd_jd79676_frame_bytes(stream->width, stream->height));
    uc_cmd(stream, UC_DRF, (const uint8_t[]) {0x00}, 1);
}

/* Once BUSY_N is high again: the drivers off. Registers and RAM survive POF. */
static inline void epd_jd79676_rest(const epd_uc8179_t *stream)
{
    uc_cmd(stream, UC_POF, NULL, 0);
}

/* Deep sleep: RAM and registers are lost, so waking needs a hardware reset and init. */
static inline void epd_jd79676_sleep(const epd_uc8179_t *stream)
{
    uc_cmd(stream, UC_POF, NULL, 0);
    uc_cmd(stream, EPD_UC_WAIT, NULL, 0);
    uc_cmd(stream, UC_DSLP, (const uint8_t[]) {UC_DSLP_CHECK}, 1);
}
