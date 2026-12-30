// @req HW-209. The library's plain C with only the value-bit fix, the reference. In a namespace, so both copies link into
// one program.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace plain {
#include PLAIN_JPEGDEC
}
#include "compare.h"

extern "C" void jpeg_s3_row16(const uint8_t *y_left, const uint8_t *y_right, const uint8_t *cb, const uint8_t *cr, uint16_t *out);

size_t plain_decoder_bytes()
{
    return sizeof(plain::JPEGDEC);
}

picture_hash plain_decode(void *memory, const uint8_t *jpeg, size_t length, uint16_t *framebuffer)
{
    return decode_picture<plain::JPEGDEC, plain::JPEGDRAW>(memory, jpeg, length, framebuffer, plain::RGB565_LITTLE_ENDIAN);
}

static __attribute__((aligned(16))) int16_t s_blocks[6 * 64];
static __attribute__((aligned(16))) uint16_t s_scalar[16 * 16], s_vector[16 * 16];
static plain::JPEGIMAGE s_image;
static uint32_t s_state = 1;

static uint32_t random_word()
{
    s_state ^= s_state << 13, s_state ^= s_state >> 17, s_state ^= s_state << 5;
    return s_state;
}

static void convert_422(uint16_t *out)
{
    const uint8_t *y = reinterpret_cast<const uint8_t *>(s_blocks), *cb = y + 2 * 128, *cr = y + 3 * 128;
    for (int row = 0; row < 8; row++) jpeg_s3_row16(y + 8 * row, y + 128 + 8 * row, cb + 8 * row, cr + 8 * row, out + 16 * row);
}

static void convert_420(uint16_t *out)
{
    const uint8_t *y = reinterpret_cast<const uint8_t *>(s_blocks), *cb = y + 4 * 128, *cr = y + 5 * 128;
    for (int row = 0; row < 16; row++) {
        const uint8_t *left = y + (row < 8 ? 8 * row : 256 + 8 * (row - 8));
        jpeg_s3_row16(left, left + 128, cb + 8 * (row >> 1), cr + 8 * (row >> 1), out + 16 * row);
    }
}

static unsigned long compare_rows(int sampling, unsigned long *pixels)
{
    int rows = sampling == 422 ? 8 : 16;
    memset(s_scalar, 0xA5, sizeof s_scalar);
    memset(s_vector, 0x5A, sizeof s_vector);
    s_image.usPixels = s_scalar;
    if (sampling == 422) {
        plain::JPEGPutMCU21(&s_image, 0, 16);
        convert_422(s_vector);
    } else {
        plain::JPEGPutMCU22(&s_image, 0, 16);
        convert_420(s_vector);
    }
    unsigned long wrong = 0;
    for (int pixel = 0; pixel < 16 * rows; pixel++) wrong += s_scalar[pixel] != s_vector[pixel];
    *pixels += 16 * rows;
    return wrong;
}

/* Y, Cb and Cr are bytes, so the three sums, shifted down, lie in -384..511. */
static unsigned long compare_clamp()
{
    unsigned long wrong = 0;
    for (int value = -384; value <= 511; value++) {
        int clamped = value < 0 ? 0 : value > 255 ? 255 : value;
        wrong += plain::usRangeTableB[value & 0x3ff] != clamped >> 3;
        wrong += plain::usRangeTableG[value & 0x3ff] != (clamped >> 2) << 5;
        wrong += plain::usRangeTableR[value & 0x3ff] != (clamped >> 3) << 11;
    }
    return wrong;
}

void check_vector_row()
{
    s_image.ucPixelType = plain::RGB565_LITTLE_ENDIAN;
    s_image.iWidth = 4096;
    s_image.sMCUs = s_blocks;
    uint8_t *bytes = reinterpret_cast<uint8_t *>(s_blocks);
    unsigned long wrong = 0, pixels = 0;
    printf("@@TABLES wrong %lu\n", compare_clamp());
    /* One chroma value a block: two blocks of 4:2:2 cover all 256 luminances. */
    for (int cb = 0; cb < 256; cb++) {
        for (int cr = 0; cr < 256; cr++) {
            memset(bytes + 2 * 128, cb, 64);
            memset(bytes + 3 * 128, cr, 64);
            for (int half = 0; half < 2; half++) {
                for (int sample = 0; sample < 64; sample++) {
                    int luminance = half * 128 + sample;
                    bytes[sample] = static_cast<uint8_t>(luminance);
                    bytes[128 + sample] = static_cast<uint8_t>(luminance + 64);
                }
                wrong += compare_rows(422, &pixels);
            }
        }
        if (cb % 32 == 31) vTaskDelay(1);
    }
    printf("@@EXHAUSTIVE pixels %lu wrong %lu\n", pixels, wrong);
    unsigned long random_wrong = 0, random_pixels = 0;
    static const uint8_t edges[] = { 0, 127, 128, 255 };
    for (int round = 0; round < 100000; round++) {
        for (int word = 0; word < 6 * 128 / 4; word++) reinterpret_cast<uint32_t *>(s_blocks)[word] = random_word();
        if (round & 1)
            for (int sample = 0; sample < 6 * 128; sample += 3) bytes[sample] = edges[random_word() & 3];
        random_wrong += compare_rows(round % 4 < 2 ? 422 : 420, &random_pixels);
        if (round % 5000 == 0) vTaskDelay(1);
    }
    printf("@@RANDOM pixels %lu wrong %lu\n", random_pixels, random_wrong);
}
