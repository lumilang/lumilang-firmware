/* @req HW-185 - the JPEG probe and refusals on real files; CI's "JPEG decode refusals" step has the cc line and the fixture notes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image_decode.h"

static int checks = 0;
static int failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        checks++;                                                                 \
        if (!(condition)) {                                                       \
            failures++;                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);  \
        }                                                                         \
    } while (0)

static const char *fixture_directory;

static uint8_t *load(const char *name, size_t *length)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", fixture_directory, name);
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    uint8_t *bytes = malloc(65536);
    *length = fread(bytes, 1, 65536, file);
    fclose(file);
    return bytes;
}

static void test_baseline_420_is_aligned_to_its_sixteen_pixel_block(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_420_40x24.jpg", &length);
    image_jpeg_info_t info;
    CHECK(image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_OK);
    CHECK(info.width == 40 && info.height == 24 && info.components == 3);
    CHECK(info.block_width == 16 && info.block_height == 16);
    CHECK(info.stride_pixels == 48 && info.row_count == 32);
    CHECK(info.decoded_bytes == 48 * 32 * 2);
    free(jpeg);
}

static void test_baseline_444_is_aligned_to_its_eight_pixel_block(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_444_20x12.jpg", &length);
    image_jpeg_info_t info;
    CHECK(image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_OK);
    CHECK(info.block_width == 8 && info.block_height == 8);
    CHECK(info.stride_pixels == 24 && info.row_count == 16);
    CHECK(info.decoded_bytes == 24 * 16 * 2);
    free(jpeg);
}

static void test_a_picture_already_on_its_blocks_gains_no_padding(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_420_32x16.jpg", &length);
    image_jpeg_info_t info;
    CHECK(image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_OK);
    CHECK(info.stride_pixels == 32 && info.row_count == 16 && info.decoded_bytes == 32 * 16 * 2);
    free(jpeg);
}

static void test_baseline_422_is_sixteen_across_and_eight_down(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_422_24x16.jpg", &length);
    image_jpeg_info_t info;
    CHECK(image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_OK);
    CHECK(info.block_width == 16 && info.block_height == 8);
    CHECK(info.stride_pixels == 32 && info.row_count == 16);
    free(jpeg);
}

static void test_progressive_is_named_not_decoded(void)
{
    size_t length;
    uint8_t *jpeg = load("progressive_40x24.jpg", &length);
    image_decoded_t decoded;
    CHECK(image_decode_jpeg(jpeg, length, 1 << 20, &decoded) == IMAGE_DECODE_PROGRESSIVE);
    CHECK(decoded.pixels == NULL);
    free(jpeg);
}

static void test_a_size_the_codec_refuses_is_unsupported(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_5x5.jpg", &length);
    image_jpeg_info_t info;
    CHECK(image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_UNSUPPORTED);
    free(jpeg);
}

static void test_a_header_that_stops_short_is_not_a_jpeg(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_420_40x24.jpg", &length);
    image_jpeg_info_t info;
    size_t frame_end = 0;
    for (size_t at = 0; at + 4 < length && !frame_end; at++) {
        if (jpeg[at] == 0xFF && jpeg[at + 1] == 0xC0) frame_end = at + 2 + (size_t) (jpeg[at + 2] << 8 | jpeg[at + 3]);
    }
    CHECK(frame_end > 0 && frame_end < length);
    for (size_t cut = 0; cut < frame_end; cut += 7) {
        CHECK(image_decode_probe(jpeg, cut, &info) == IMAGE_DECODE_NOT_JPEG);
    }
    CHECK(image_decode_probe(jpeg, frame_end - 1, &info) == IMAGE_DECODE_NOT_JPEG);
    CHECK(image_decode_probe(jpeg, frame_end, &info) == IMAGE_DECODE_OK);   /* the header is all the probe needs */
    free(jpeg);
    const uint8_t text[] = "GIF89a, not a picture at all";
    CHECK(image_decode_probe(text, sizeof text, &info) == IMAGE_DECODE_NOT_JPEG);
    const uint8_t scan_first[] = { 0xFF, 0xD8, 0xFF, 0xDA, 0x00, 0x04, 0x00, 0x00 };
    CHECK(image_decode_probe(scan_first, sizeof scan_first, &info) == IMAGE_DECODE_NOT_JPEG);
}

static void test_another_frame_kind_is_unsupported(void)
{
    /* SOF3 (lossless), 8-bit, 8x8, one component */
    const uint8_t lossless[] = { 0xFF, 0xD8, 0xFF, 0xC3, 0x00, 0x0B, 8, 0, 8, 0, 8, 1, 1, 0x11, 0 };
    image_jpeg_info_t info;
    CHECK(image_decode_probe(lossless, sizeof lossless, &info) == IMAGE_DECODE_UNSUPPORTED);
}

/* SURF-65: TEM and RST0 carry no length; a walk that reads one lands on a 16x16 frame hidden in APP1 before the real 6000x3000. */
static void test_a_frame_hidden_behind_a_marker_without_length_is_refused(void)
{
    static const uint8_t hidden[] = { 0xFF, 0xC0, 0x00, 0x0B, 8, 0x00, 0x10, 0x00, 0x10, 1, 1, 0x11, 0 };
    static const uint8_t real[] = { 0xFF, 0xC0, 0x00, 0x0B, 8, 0x0B, 0xB8, 0x17, 0x70, 1, 1, 0x11, 0 };
    const size_t landing = 2 + 2 + 0xFFE1, real_at = 6 + 0xFFFF;
    uint8_t *jpeg = calloc(1, real_at + sizeof real);
    memcpy(jpeg, (const uint8_t[]) { 0xFF, 0xD8, 0xFF, 0x01, 0xFF, 0xE1, 0xFF, 0xFF }, 8);
    memcpy(jpeg + landing, hidden, sizeof hidden);
    memcpy(jpeg + real_at, real, sizeof real);
    image_jpeg_info_t info;
    image_decoded_t decoded;
    for (unsigned marker = 0x01; marker <= 0xD7; marker = marker == 0x01 ? 0xD0 : marker + 1) {
        jpeg[3] = (uint8_t) marker;
        CHECK(image_decode_probe(jpeg, real_at + sizeof real, &info) == IMAGE_DECODE_UNSUPPORTED);
        CHECK(image_decode_jpeg(jpeg, real_at + sizeof real, 8 << 20, &decoded) == IMAGE_DECODE_UNSUPPORTED);
    }
    free(jpeg);
}

static void test_budget_is_enforced_before_the_codec_is_asked(void)
{
    size_t length;
    uint8_t *jpeg = load("baseline_420_40x24.jpg", &length);
    image_decoded_t decoded;
    CHECK(image_decode_jpeg(jpeg, length, 48 * 32 * 2 - 1, &decoded) == IMAGE_DECODE_TOO_LARGE);
    /* One byte more reaches the codec, which this host does not have: refused by name, not blank. */
    CHECK(image_decode_jpeg(jpeg, length, 48 * 32 * 2, &decoded) == IMAGE_DECODE_NO_DECODER);
    CHECK(decoded.pixels == NULL);
    free(jpeg);
}

static void test_every_status_has_its_own_words(void)
{
    for (int first = IMAGE_DECODE_OK; first <= IMAGE_DECODE_HARDWARE; first++) {
        CHECK(strcmp(image_decode_status_text((image_decode_status_t) first), "unknown") != 0);
        for (int second = first + 1; second <= IMAGE_DECODE_HARDWARE; second++) {
            CHECK(strcmp(image_decode_status_text((image_decode_status_t) first),
                         image_decode_status_text((image_decode_status_t) second)) != 0);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FIXTURE_DIRECTORY\n", argv[0]);
        return 2;
    }
    fixture_directory = argv[1];
    test_baseline_420_is_aligned_to_its_sixteen_pixel_block();
    test_baseline_444_is_aligned_to_its_eight_pixel_block();
    test_a_picture_already_on_its_blocks_gains_no_padding();
    test_baseline_422_is_sixteen_across_and_eight_down();
    test_progressive_is_named_not_decoded();
    test_a_size_the_codec_refuses_is_unsupported();
    test_a_header_that_stops_short_is_not_a_jpeg();
    test_another_frame_kind_is_unsupported();
    test_a_frame_hidden_behind_a_marker_without_length_is_refused();
    test_budget_is_enforced_before_the_codec_is_asked();
    test_every_status_has_its_own_words();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
