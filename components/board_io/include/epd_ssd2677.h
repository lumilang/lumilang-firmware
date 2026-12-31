/* @req HW-205. SSD2677 black/white e-paper (800x480 on the Seeed reTerminal Sticky): the command stream, portable so
 * components/board_io/test/test_board_io_epd.c checks it on the host; epd_panel.c sends it over esp_lcd and waits on BUSY_N.
 * Commands: Solomon Systech SSD2677 datasheet 1.0 (00h PSR, 04h PON, 02h POF, 07h DSLP, 10h DTM1, 12h DRF, 40h TSC, 61h TRES,
 * 70h REV). The start values, the waveform per temperature (E0h/E6h/A5h) and the two-bit pixel stream are Seeed's seeed_epaper2
 * reference (MIT, Seeed-Projects/reterminal-sticky-playground-registry @5f902482,
 * firmwares/pip/source/components/seeed_epaper2/driver/ssd2677.c): those values are the reference's (NOTICE); the code is written here. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Same shape as epd_uc8179.h's send: command -1 continues the previous data phase, EPD_UC_WAIT blocks until idle. */
typedef void (*epd_ssd2677_send_function)(void *context, int command, const uint8_t *data, size_t length);
/* One byte the controller answers to `command`, or -1 when the bus refused the read. */
typedef int (*epd_ssd2677_read_function)(void *context, int command);
#ifndef EPD_UC_WAIT
#define EPD_UC_WAIT 0x100   // namecheck: ok epd_uc8179.h's name for the same pseudo-command
#endif
#define EPD_SSD2677_PAUSE 0x101   /* 10 ms, after a waveform load (Seeed's reference waits so) */

#define EPD_SSD2677_PARTIALS_PER_FULL 10
/* Input bytes encoded per data phase: each 1-bit byte becomes two 2-bit bytes. */
#define EPD_SSD2677_CHUNK 64

typedef struct {
    epd_ssd2677_send_function send;
    epd_ssd2677_read_function read;
    void *context;
    int width, height;
    int partials;  /* since the last full refresh; -1 until the glass holds a known image */
    bool powered;  /* PON is on: partials keep it, a full refresh's rest and sleep turn it off */
    bool partial;  /* the refresh in flight is a partial one */
} epd_ssd2677_t;

static inline void ssd2677_command(const epd_ssd2677_t *stream, int command, const uint8_t *data, size_t length)
{
    stream->send(stream->context, command, data, length);
}

/* After a hardware reset and BUSY_N idle: OTP waveforms, 800 x 480 in two-bit pixels. */
static inline void epd_ssd2677_init(epd_ssd2677_t *stream)
{
    ssd2677_command(stream, 0x00, (const uint8_t[]) {0x2f, 0x0e}, 2);   /* PSR */
    ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
    ssd2677_command(stream, 0x06, (const uint8_t[]) {0x0f, 0x8b, 0x93, 0xc1}, 4);   /* booster */
    ssd2677_command(stream, 0xe7, (const uint8_t[]) {0xc1}, 1);
    ssd2677_command(stream, 0x30, (const uint8_t[]) {0x08}, 1);   /* PLL */
    ssd2677_command(stream, 0x50, (const uint8_t[]) {0x77}, 1);   /* CDI */
    ssd2677_command(stream, 0x62, (const uint8_t[]) {0x76, 0x76, 0x76, 0x5a, 0x9d, 0x8a, 0x76, 0x62}, 8);
    ssd2677_command(stream, 0x61, (const uint8_t[]) {0x03, 0x20, 0x02, 0xa8}, 4);   /* TRES as the reference sends it */
    ssd2677_command(stream, 0xe0, (const uint8_t[]) {0x10}, 1);
    ssd2677_command(stream, 0x65, (const uint8_t[]) {0x00, 0x00, 0x00, 0x00}, 4);   /* GSST */
    ssd2677_command(stream, 0xe9, (const uint8_t[]) {0x01}, 1);
    ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
    stream->powered = false;
    stream->partials = -1;
}

/* The OTP waveform for `temperature` in degrees Celsius (the reference's buckets; 128 and up is a bad reading, read as the coldest). */
static inline uint8_t epd_ssd2677_waveform(int temperature, bool full)
{
    static const uint8_t FULL[] = {0xe8, 0xeb, 0xee, 0xf1}, PARTIAL[] = {0x08, 0x0f, 0x19, 0x23};
    int bucket = temperature < 0 || temperature > 127 || temperature <= 10 ? 0 : temperature <= 20 ? 1 : temperature <= 30 ? 2 : 3;
    return full ? FULL[bucket] : PARTIAL[bucket];
}

/* Two bits a pixel, MSB first: a full frame sends 11 for white and 00 for black; a partial sends (old, new). */
static inline void ssd2677_pack(uint8_t old, uint8_t now, uint8_t out[2])
{
    out[0] = out[1] = 0;
    for (int bit = 0; bit < 8; bit++) {
        unsigned pair = (unsigned) (((old >> (7 - bit)) & 1) << 1 | ((now >> (7 - bit)) & 1));
        out[bit >> 2] |= (uint8_t) (pair << (6 - (bit & 3) * 2));
    }
}

static inline void ssd2677_stream(const epd_ssd2677_t *stream, const uint8_t *frame, const uint8_t *old)
{
    uint8_t out[EPD_SSD2677_CHUNK * 2];
    size_t total = (size_t) stream->width / 8 * (size_t) stream->height;
    ssd2677_command(stream, 0x10, NULL, 0);
    for (size_t offset = 0; offset < total; offset += EPD_SSD2677_CHUNK) {
        size_t count = total - offset < EPD_SSD2677_CHUNK ? total - offset : EPD_SSD2677_CHUNK;
        for (size_t index = 0; index < count; index++) {
            ssd2677_pack(old[offset + index], frame[offset + index], out + index * 2);
        }
        ssd2677_command(stream, -1, out, count * 2);
    }
}

/* One whole frame, 1 = white, rows top to bottom. `shown` is what the glass holds now, or NULL when unknown, which forces a
 * full refresh. Ends with DRF: arm the BUSY_N wait before calling. Returns true for a full refresh. */
static inline bool epd_ssd2677_frame(epd_ssd2677_t *stream, const uint8_t *frame, const uint8_t *shown)
{
    bool full = !shown || stream->partials < 0 || stream->partials >= EPD_SSD2677_PARTIALS_PER_FULL;
    ssd2677_command(stream, 0x40, NULL, 0);   /* the controller's own sensor; it answers once idle */
    ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
    int temperature = stream->read(stream->context, -1);
    ssd2677_command(stream, 0xe0, (const uint8_t[]) {0x12}, 1);
    ssd2677_command(stream, 0xe6, (const uint8_t[]) {epd_ssd2677_waveform(temperature, full)}, 1);
    ssd2677_command(stream, 0xa5, NULL, 0);   /* load that waveform */
    ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
    ssd2677_command(stream, EPD_SSD2677_PAUSE, NULL, 0);
    ssd2677_stream(stream, frame, full ? frame : shown);   /* full: old = new, so every pair is 00 or 11 */
    if (!stream->powered) {
        ssd2677_command(stream, 0x04, NULL, 0);
        ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
        stream->powered = true;
    }
    ssd2677_command(stream, 0x12, (const uint8_t[]) {0x00}, 1);
    stream->partial = !full;
    stream->partials = full ? 0 : stream->partials + 1;
    return full;
}

/* Once BUSY_N is high again: a full refresh turns the drivers off, a partial one keeps them on for the next. */
static inline void epd_ssd2677_rest(epd_ssd2677_t *stream)
{
    if (!stream->partial && stream->powered) {
        ssd2677_command(stream, 0x02, (const uint8_t[]) {0x00}, 1);
        stream->powered = false;
    }
}

/* Deep sleep: RAM is lost, so waking needs a hardware reset and init, and the next frame is full. */
static inline void epd_ssd2677_sleep(epd_ssd2677_t *stream)
{
    if (stream->powered) {
        ssd2677_command(stream, 0x02, (const uint8_t[]) {0x00}, 1);
        ssd2677_command(stream, EPD_UC_WAIT, NULL, 0);
        stream->powered = false;
    }
    ssd2677_command(stream, 0x07, (const uint8_t[]) {0xa5}, 1);
    stream->partials = -1;
}
