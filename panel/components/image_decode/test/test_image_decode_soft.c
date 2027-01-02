/* @req HW-282. The software decoder on the host; test_image_decode_soft.py builds and runs it under the sanitizers. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image_decode.h"

static int checks, failures;
#define CHECK(condition) do { checks++; if (!(condition)) { failures++; \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); } } while (0)

typedef struct {
    uint8_t *bytes;
    size_t length;
} file_t;

static file_t read_file(const char *directory, const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    FILE *stream = fopen(path, "rb");
    if (!stream) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    fseek(stream, 0, SEEK_END);
    file_t file = { NULL, (size_t) ftell(stream) };
    rewind(stream);
    file.bytes = malloc(file.length ? file.length : 1);
    if (fread(file.bytes, 1, file.length, stream) != file.length) exit(2);
    fclose(stream);
    return file;
}

/* Probe and decode into memory of exactly the picture's size, so a write past it is caught. */
static image_decode_status_t decode(const uint8_t *jpeg, size_t length, image_jpeg_info_t *info, uint16_t **out)
{
    *out = NULL;
    image_decode_status_t status = image_decode_probe(jpeg, length, info);
    if (status != IMAGE_DECODE_OK) return status;
    if ((uint64_t) info->width * info->height > 800 * 480) return IMAGE_DECODE_TOO_LARGE;
    uint16_t *pixels = calloc((size_t) info->width * info->height, sizeof *pixels);
    status = image_decode_jpeg_into(jpeg, length, info, pixels);
    if (status == IMAGE_DECODE_OK) *out = pixels;
    else free(pixels);
    return status;
}

static bool near_colour(uint16_t pixel, int red, int green, int blue)
{
    int found_red = (pixel >> 11) << 3, found_green = ((pixel >> 5) & 63) << 2, found_blue = (pixel & 31) << 3;
    return abs(found_red - red) <= 24 && abs(found_green - green) <= 24 && abs(found_blue - blue) <= 24;
}

static void test_the_colours_arrive_with_red_in_the_top_bits(const char *fixtures)
{
    file_t jpeg = read_file(fixtures, "baseline_420_40x24.jpg");
    image_jpeg_info_t info;
    uint16_t *pixels;
    CHECK(decode(jpeg.bytes, jpeg.length, &info, &pixels) == IMAGE_DECODE_OK);
    if (pixels) {
        CHECK(near_colour(pixels[8 * info.width + 8], 220, 30, 30));
        CHECK(near_colour(pixels[8 * info.width + 24], 30, 200, 41));
        CHECK(near_colour(pixels[8 * info.width + 36], 30, 41, 221));
        CHECK(near_colour(pixels[20 * info.width + 20], 255, 255, 255));
    }
    free(pixels);
    image_decoded_t decoded;
    CHECK(image_decode_jpeg(jpeg.bytes, jpeg.length, 1 << 20, &decoded) == IMAGE_DECODE_OK);
    CHECK(decoded.width == 40 && decoded.height == 24 && decoded.stride_pixels == 40);
    image_decode_release(&decoded);
    free(jpeg.bytes);
}

/* Values that end past the bit window; the reference is computed from the coefficients (library_inputs.py). */
static void test_a_value_past_the_bit_window_is_read_whole(const char *reference)
{
    file_t jpeg = read_file(reference, "long_codes.jpg"), luminance = read_file(reference, "long_codes.luminance");
    image_jpeg_info_t info;
    uint16_t *pixels;
    CHECK(decode(jpeg.bytes, jpeg.length, &info, &pixels) == IMAGE_DECODE_OK);
    bool sized = pixels && luminance.length == (size_t) info.width * info.height;
    CHECK(sized);
    size_t wrong = 0;
    for (size_t at = 0; sized && at < luminance.length; at++) {
        wrong += abs(((pixels[at] >> 5) & 63) - (luminance.bytes[at] >> 2)) > 1;   /* one step is rounding */
    }
    CHECK(!wrong);
    free(pixels);
    free(jpeg.bytes);
    free(luminance.bytes);
}

static void test_a_picture_that_is_not_whole_and_plain_is_refused(const char *fixtures)
{
    file_t good = read_file(fixtures, "viewer_420_64x48.jpg"), progressive = read_file(fixtures, "progressive_40x24.jpg");
    image_jpeg_info_t info;
    uint16_t *pixels;
    CHECK(decode(progressive.bytes, progressive.length, &info, &pixels) == IMAGE_DECODE_PROGRESSIVE);
    const size_t missing[] = { 1, 2, good.length / 20 };   /* the decoder alone takes each of these as whole */
    for (unsigned cut = 0; cut < 3; cut++) {
        CHECK(decode(good.bytes, good.length - missing[cut], &info, &pixels) == IMAGE_DECODE_NOT_JPEG);
    }
    uint8_t *padded = calloc(1, good.length + 32);
    memcpy(padded, good.bytes, good.length);
    CHECK(decode(padded, good.length + 32, &info, &pixels) == IMAGE_DECODE_OK);   /* a sender may pad with zeros */
    free(pixels);
    padded[3] = 0xE1;   /* the first segment as APP1: EXIF is not for this decoder */
    CHECK(decode(padded, good.length, &info, &pixels) == IMAGE_DECODE_UNSUPPORTED);
    free(padded);
    free(good.bytes);
    free(progressive.bytes);
}

/* A Huffman table with more codes than a length holds makes the decoder write past its tables: refused at the header. */
static void test_an_overfull_huffman_table_is_refused(const char *fixtures)
{
    file_t good = read_file(fixtures, "viewer_420_64x48.jpg");
    image_jpeg_info_t info;
    uint16_t *pixels;
    unsigned tables = 0;
    for (size_t at = 2; at + 4 <= good.length && good.bytes[at + 1] != 0xDA;
         at += 2 + (size_t) (good.bytes[at + 2] << 8 | good.bytes[at + 3])) {
        if (good.bytes[at + 1] != 0xC4) continue;
        uint8_t *bytes = malloc(good.length), *counts = bytes + at + 5;   /* the segment's first table */
        memcpy(bytes, good.bytes, good.length);
        unsigned total = 0;
        for (int bits = 0; bits < 16; bits++) total += counts[bits], counts[bits] = 0;
        counts[total < 256 ? 0 : 7] = (uint8_t) total;   /* the same symbols, all at one short length */
        CHECK(decode(bytes, good.length, &info, &pixels) == IMAGE_DECODE_UNSUPPORTED);
        tables++;
        free(bytes);
    }
    CHECK(tables > 0);
    free(good.bytes);
}

/* A server's box is any size: odd ones decode, each into exactly its own pixels. */
static void test_any_size_decodes(const char *reference)
{
    file_t names = read_file(reference, "sizes.txt");
    int decoded = 0;
    for (char *name = strtok((char *) names.bytes, "\n"); name && *name; name = strtok(NULL, "\n")) {
        file_t jpeg = read_file(reference, name);
        image_jpeg_info_t info;
        uint16_t *pixels;
        CHECK(decode(jpeg.bytes, jpeg.length, &info, &pixels) == IMAGE_DECODE_OK);
        decoded += pixels != NULL;
        free(pixels);
        free(jpeg.bytes);
    }
    CHECK(decoded >= 20);
    free(names.bytes);
}

/* The longest blocks, many stuffed zeros and many restart markers, and headers that name what is not supported
 * (library_inputs.py): by the probe, and by the decoder alone for a caller that did not ask it. */
static void test_what_is_supported_is_drawn_and_the_rest_refused(const char *reference)
{
    file_t names = read_file(reference, "blocks.txt");
    int seen = 0;
    for (char *name = strtok((char *) names.bytes, "\n"); name && *name; name = strtok(NULL, "\n"), seen++) {
        file_t jpeg = read_file(reference, name);
        image_jpeg_info_t info;
        uint16_t *pixels = NULL;
        image_decode_status_t status = decode(jpeg.bytes, jpeg.length, &info, &pixels);
        bool drawn = !strncmp(name, "drawn-", 6);
        if ((status == IMAGE_DECODE_OK) != drawn) fprintf(stderr, "%s: %d\n", name, (int) status);
        CHECK((status == IMAGE_DECODE_OK) == drawn);
        if (!drawn && status != IMAGE_DECODE_TOO_LARGE) {
            static uint16_t unasked[64 * 48];
            image_jpeg_info_t given = { .width = 64, .height = 48 };
            CHECK(image_decode_jpeg_into(jpeg.bytes, jpeg.length, &given, unasked) != IMAGE_DECODE_OK);
        }
        size_t other = 0;
        for (size_t at = 0; strstr(name, "a-restart") && pixels && at < (size_t) info.width * info.height; at++) other += pixels[at] != pixels[0];
        CHECK(!other);   /* one flat grey */
        free(pixels);
        free(jpeg.bytes);
    }
    CHECK(seen >= 40);
    free(names.bytes);
}

/* A copy of the seed, exactly as long as it says, sometimes cut short, with some bytes changed. */
static void fuzz(const char *fixtures, int rounds)
{
    static const char *const seeds[] = { "viewer_422_64x48.jpg", "viewer_420_64x48.jpg", "viewer_422_restart_64x48.jpg",
                                         "baseline_444_20x12.jpg", "baseline_5x5.jpg", "baseline_422_24x16.jpg" };
    enum { SEEDS = sizeof seeds / sizeof seeds[0] };
    file_t loaded[SEEDS];
    for (int seed = 0; seed < SEEDS; seed++) loaded[seed] = read_file(fixtures, seeds[seed]);
    unsigned state = 1;
    int decoded = 0;
    for (int round = 0; round < rounds; round++) {
        const file_t *seed = &loaded[round % SEEDS];
        size_t length = seed->length;
        if (rand_r(&state) % 8 == 0) length = 1 + (size_t) rand_r(&state) % length;
        uint8_t *bytes = malloc(length);
        memcpy(bytes, seed->bytes, length);
        int changes = 1 + rand_r(&state) % (round % 3 ? 4 : 24);
        size_t reach = round % 2 && length > 640 ? 640 : length;   /* half the rounds aim at the headers */
        for (int change = 0; change < changes; change++) {
            size_t at = (size_t) rand_r(&state) % reach;
            int kind = rand_r(&state) % 4;
            bytes[at] = kind == 0 ? 0xFF : kind == 1 ? 0 : kind == 2 ? (uint8_t) rand_r(&state)
                                                                     : (uint8_t) (bytes[at] ^ (1 << (rand_r(&state) % 8)));
        }
        image_jpeg_info_t info;
        uint16_t *pixels;
        decoded += decode(bytes, length, &info, &pixels) == IMAGE_DECODE_OK;
        free(pixels);
        free(bytes);
    }
    printf("fuzz: %d mutated pictures, %d decoded, no fault\n", rounds, decoded);
    for (int seed = 0; seed < SEEDS; seed++) free(loaded[seed].bytes);
}

bool library_direct_decode(void *decoder_memory, const uint8_t *jpeg, size_t length);
size_t library_direct_bytes(void);

/* The library's own inputs and corruption loops: nothing may fault. The first loop breaks header bytes the decoder
 * alone cannot take and the header gate refuses, so it never goes past that gate. */
static void library_inputs(const char *directory)
{
    void *decoder = malloc(library_direct_bytes());
    file_t names = read_file(directory, "names.txt");
    int pictures = 0, taken = 0;
    image_jpeg_info_t info;
    uint16_t *pixels;
    for (size_t at = 0; at < names.length; at++) {
        char name[80];
        size_t end = at;
        while (end < names.length && names.bytes[end] != '\n') end++;
        snprintf(name, sizeof name, "%.*s.jpg", (int) (end - at), (const char *) names.bytes + at);
        at = end;
        file_t picture = read_file(directory, name);
        bool ok = decode(picture.bytes, picture.length, &info, &pixels) == IMAGE_DECODE_OK;
        free(pixels);
        library_direct_decode(decoder, picture.bytes, picture.length);
        if (!strcmp(name, "tulips.jpg") || !strcmp(name, "sciopero.jpg") || !strcmp(name, "st_peters.jpg")) CHECK(ok);
        pictures++, taken += ok;
        free(picture.bytes);
    }
    file_t tulips = read_file(directory, "tulips.jpg");
    uint8_t *bytes = malloc(tulips.length);
    int inverted = 0, random_taken = 0, past_gate = 0;
    unsigned state = 1;
    for (size_t at = 0; at < 2000; at++) {
        memcpy(bytes, tulips.bytes, tulips.length);
        bytes[at] = (uint8_t) ~bytes[at];
        inverted += decode(bytes, tulips.length, &info, &pixels) == IMAGE_DECODE_OK;
        free(pixels);
    }
    for (int round = 0; round < 1000; round++) {
        memcpy(bytes, tulips.bytes, tulips.length);
        for (int spot = 0; spot < 2; spot++) bytes[(size_t) rand_r(&state) % tulips.length] = (uint8_t) rand_r(&state);
        random_taken += decode(bytes, tulips.length, &info, &pixels) == IMAGE_DECODE_OK;
        free(pixels);
        past_gate += library_direct_decode(decoder, bytes, tulips.length);
    }
    printf("library: %d pictures, %d taken; 2000 inverted bytes, %d taken; 1000 random pairs, %d taken, "
           "%d decoded past the gate\n", pictures, taken, inverted, random_taken, past_gate);
    CHECK(inverted > 100 && random_taken > 100 && past_gate > 100);   /* the loops reach the decoder */
    free(bytes);
    free(tulips.bytes);
    free(names.bytes);
    free(decoder);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: test_image_decode_soft FIXTURES REFERENCE FUZZ_ROUNDS [LIBRARY_INPUTS]\n");
        return 2;
    }
    test_the_colours_arrive_with_red_in_the_top_bits(argv[1]);
    test_a_value_past_the_bit_window_is_read_whole(argv[2]);
    test_a_picture_that_is_not_whole_and_plain_is_refused(argv[1]);
    test_an_overfull_huffman_table_is_refused(argv[1]);
    test_any_size_decodes(argv[2]);
    test_what_is_supported_is_drawn_and_the_rest_refused(argv[2]);
    fuzz(argv[1], atoi(argv[3]));
    if (argc > 4) library_inputs(argv[4]);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
