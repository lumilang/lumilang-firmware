/* @req HW-248. A raw parallel e-paper's grey waveform, portable so test_board_io_epd_parallel.c checks it on the host: per pass,
 * each 4-bit grey becomes the 2-bit source code its matrix row holds (1 darkens, 2 lightens, 0 and 3 leave the pixel), four
 * pixels to a byte with the first pixel in the top bits. The matrices and the two-nibble lookup follow FastEPD (Apache-2.0,
 * bitbank2/FastEPD d0abaf07, NOTICE), changed to build one pass's table at a time; epd_parallel.c clocks the rows out. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EPD_WAVEFORM_GREYS 16
#define EPD_WAVEFORM_DARKEN 0x55    /* every pixel of a byte pushed towards black */
#define EPD_WAVEFORM_LIGHTEN 0xAA   /* ... towards white */
#define EPD_WAVEFORM_NEUTRAL 0x00   /* no drive: the panel's discharge row */

/* 16 greys (0 black .. 15 white) by 8 passes from white: the matrix TRMNL's firmware runs on the TRMNL X (FastEPD u8GrayMatrix). */
static const uint8_t EPD_WAVEFORM_GREY[EPD_WAVEFORM_GREYS * 8] = {
    2, 2, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 2, 1, 2, 2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2,
    2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 1, 2, 2, 1, 2, 2, 1, 1, 1, 2, 1, 2, 2, 2, 2, 1, 1, 2, 1, 2,
    1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2,
    2, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
};

/* The 4.7 inch ED047TC1's matrix in FastEPD, which LILYGO bundles for the T5 E-Paper S3 Pro (u8M5Matrix). */
static const uint8_t EPD_WAVEFORM_COMPACT[EPD_WAVEFORM_GREYS * 8] = {
    1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 1, 1, 2, 1, 1, 1, 2, 2, 1, 1, 1, 1, 2, 1, 2, 2, 1, 1, 2, 2, 1, 1,
    2, 2, 2, 2, 1, 1, 2, 1, 2, 2, 1, 1, 1, 2, 2, 1, 2, 2, 1, 1, 2, 1, 1, 2, 2, 2, 2, 1, 2, 1, 1, 2,
    2, 2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2, 1, 1, 1, 1, 2, 1, 2, 2,
    2, 2, 1, 1, 2, 1, 2, 2, 2, 1, 1, 2, 2, 1, 2, 2, 2, 2, 1, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
};

/* One pass's lookup: a byte of two greys (first pixel in the high nibble) to their two codes, in the top half of an output
 * byte (high) or the bottom half (low). mirror_x swaps the pair, for glass whose source driver runs right to left. */
typedef struct {
    uint8_t high[256], low[256];
} epd_waveform_pass_t;

static inline void epd_waveform_pass(const uint8_t *matrix, int passes, int pass, bool mirror_x, epd_waveform_pass_t *out)
{
    for (int pair = 0; pair < 256; pair++) {
        int first = matrix[(pair >> 4) * passes + pass] & 3, second = matrix[(pair & 15) * passes + pass] & 3;
        uint8_t codes = (uint8_t) (mirror_x ? second << 2 | first : first << 2 | second);
        out->low[pair] = codes;
        out->high[pair] = (uint8_t) (codes << 4);
    }
}

/* A row of `width` greys (width / 2 bytes) to its codes (width / 4 bytes); width a multiple of 4. */
static inline void epd_waveform_row(const epd_waveform_pass_t *table, const uint8_t *greys, int width, bool mirror_x, uint8_t *codes)
{
    int pairs = width / 2;
    for (int column = 0; column < width / 4; column++) {
        codes[column] = mirror_x ? (uint8_t) (table->high[greys[pairs - 1 - 2 * column]] | table->low[greys[pairs - 2 - 2 * column]])
                                 : (uint8_t) (table->high[greys[2 * column]] | table->low[greys[2 * column + 1]]);
    }
}
