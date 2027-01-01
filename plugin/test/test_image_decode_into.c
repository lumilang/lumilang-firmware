/* image_decode_jpeg_into() on a chip with the JPEG codec: the codec writes rows as long as its blocks need, the caller gets
 * the picture's own. The codec is faked; its call on the chip is image_decode_codec.c. @req HW-185 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image_decode_codec.h"

static int s_fails, s_released;
#define ok(cond, what) do { if (!(cond)) { s_fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)
static image_decode_status_t s_answer = IMAGE_DECODE_OK;

image_decode_status_t image_decode_codec(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info, image_decoded_t *out)
{
    (void) jpeg, (void) length;
    if (s_answer != IMAGE_DECODE_OK) return s_answer;
    out->pixels = malloc((size_t) info->decoded_bytes);
    out->stride_pixels = info->stride_pixels;
    for (uint32_t row = 0; row < info->row_count; row++)
        for (uint32_t column = 0; column < info->stride_pixels; column++)
            out->pixels[row * info->stride_pixels + column] = column < info->width && row < info->height ? (uint16_t) (row << 8 | column) : 0xDEAD;
    return IMAGE_DECODE_OK;
}

void image_decode_release(image_decoded_t *decoded)
{
    free(decoded->pixels);
    s_released++;
}

int main(void)
{
    enum { WIDTH = 40, HEIGHT = 18 };   /* 4:2:0: rows of 48, 32 of them */
    static const uint8_t header[] = { 0xFF, 0xD8, 0xFF, 0xC0, 0, 17, 8, 0, HEIGHT, 0, WIDTH, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1 };
    image_jpeg_info_t info;
    ok(image_decode_probe(header, sizeof header, &info) == IMAGE_DECODE_OK && info.stride_pixels == 48 && info.row_count == 32, "the codec's rows are longer than the picture's");
    uint16_t pixels[WIDTH * HEIGHT + 1];
    memset(pixels, 0xAB, sizeof pixels);
    ok(image_decode_jpeg_into(header, sizeof header, &info, pixels) == IMAGE_DECODE_OK, "the picture is unpacked");
    int wrong = 0;
    for (int at = 0; at < WIDTH * HEIGHT; at++) wrong += pixels[at] != (uint16_t) ((at / WIDTH) << 8 | at % WIDTH);
    ok(!wrong, "without the padding of its blocks");
    ok(pixels[WIDTH * HEIGHT] == 0xABAB, "and nothing is written past it");
    ok(s_released == 1, "the codec's memory is given back");
    s_answer = IMAGE_DECODE_HARDWARE;
    ok(image_decode_jpeg_into(header, sizeof header, &info, pixels) == IMAGE_DECODE_HARDWARE && s_released == 1, "a codec that refuses is said so");
    printf("test_image_decode_into: %d failed\n", s_fails);
    return s_fails != 0;
}
