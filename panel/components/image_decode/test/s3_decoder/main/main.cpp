// @req HW-209. The decoder as the component ships it on the esp32s3 against the plain C reference, whole pictures:
// the same pixels block by block, into a framebuffer and through image_decode_jpeg_into; the vector row really
// called for the common layouts; and the library's corrupt inputs. The blob is run_qemu.py's.
#include <stdio.h>
#include <string.h>

#include "JPEGDEC.h"
#include "compare.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "image_decode.h"

#define WIDTH_MAX 640    /* the buffers; larger pictures are compared block by block only */
#define HEIGHT_MAX 480
#define CONTROL_NAME "generated_422_100x75"

extern "C" const uint8_t blob_start[] asm("_binary_pictures_bin_start");

extern "C" void __real_jpeg_s3_row16(const uint8_t *, const uint8_t *, const uint8_t *, const uint8_t *, uint16_t *);
static uint32_t s_row_calls;

extern "C" void __wrap_jpeg_s3_row16(const uint8_t *y_left, const uint8_t *y_right, const uint8_t *cb, const uint8_t *cr,
                                     uint16_t *out)
{
    s_row_calls++;
    __real_jpeg_s3_row16(y_left, y_right, cb, cr, out);
}

typedef enum { COMPARE, REFUSE, CORRUPT } kind_t;

typedef struct {
    char name[32];
    uint32_t kind, taken, offset, length;
} entry_t;

typedef struct {
    int width, height, components, block_width, block_height;
} frame_t;

static struct {
    void *ours, *plain;
    uint16_t *our_pixels, *plain_pixels;
    unsigned pictures, framebuffers, taken, whole_wrong, layouts, layout_wrong, corrupt, corrupt_taken, corrupt_wrong;
} harness;

static frame_t frame_of(const uint8_t *jpeg, size_t length)
{
    frame_t frame = {};
    for (size_t at = 2; at + 10 <= length && jpeg[at] == 0xFF;) {
        if (jpeg[at + 1] == 0xC0 || jpeg[at + 1] == 0xC2) {
            frame.height = jpeg[at + 5] << 8 | jpeg[at + 6];
            frame.width = jpeg[at + 7] << 8 | jpeg[at + 8];
            frame.components = jpeg[at + 9];
            frame.block_width = frame.components == 1 ? 8 : 8 * (jpeg[at + 11] >> 4);
            frame.block_height = frame.components == 1 ? 8 : 8 * (jpeg[at + 11] & 15);
            break;
        }
        at += 2 + (jpeg[at + 2] << 8 | jpeg[at + 3]);
    }
    return frame;
}

static picture_hash ours_decode(const uint8_t *jpeg, size_t length, uint16_t *framebuffer)
{
    return decode_picture<JPEGDEC, JPEGDRAW>(harness.ours, jpeg, length, framebuffer, RGB565_LITTLE_ENDIAN);
}

static bool same(const picture_hash &ours, const picture_hash &plain)
{
    return ours.whole == plain.whole && (!ours.whole || (ours.sum == plain.sum && ours.pixels == plain.pixels));
}

static uint32_t hash_of_pixels(const uint16_t *pixels, int width, int height)
{
    uint32_t sum = 0;
    for (int row = 0; row < height; row++) {
        for (int column = 0; column < width; column++) sum += pixel_hash(column, row, pixels[row * width + column]);
    }
    return sum;
}

static void fail(unsigned *count, const char *name, const char *what)
{
    (*count)++;
    printf("@@FAIL %s: %s\n", name, what);
}

/* Both write past a picture's edge into a framebuffer, so the whole buffer is compared. */
static void compare_framebuffers(const char *name, const uint8_t *jpeg, size_t length, const frame_t &frame)
{
    size_t bytes = static_cast<size_t>(frame.width + 32) * (frame.height + 32) * sizeof(uint16_t);
    memset(harness.our_pixels, 0, bytes);
    memset(harness.plain_pixels, 0, bytes);
    picture_hash ours = ours_decode(jpeg, length, harness.our_pixels);
    picture_hash plain = plain_decode(harness.plain, jpeg, length, harness.plain_pixels);
    if (ours.whole != plain.whole || memcmp(harness.our_pixels, harness.plain_pixels, bytes)) fail(&harness.whole_wrong, name, "framebuffer");
    harness.framebuffers++;
}

/* The product's call, its own probe and gate included. */
static bool product_decode(const uint8_t *jpeg, size_t length, uint16_t *pixels)
{
    image_jpeg_info_t info;
    return image_decode_probe(jpeg, length, &info) == IMAGE_DECODE_OK && info.width <= WIDTH_MAX && info.height <= HEIGHT_MAX
           && image_decode_jpeg_into(jpeg, length, &info, pixels) == IMAGE_DECODE_OK;
}

static void compare_product(const char *name, const uint8_t *jpeg, size_t length, const frame_t &frame,
                            const picture_hash &plain, bool must_take, unsigned *wrong)
{
    if (!product_decode(jpeg, length, harness.our_pixels)) {
        if (must_take) fail(wrong, name, "refused");
        return;
    }
    harness.taken++;
    if (!plain.whole || hash_of_pixels(harness.our_pixels, frame.width, frame.height) != plain.sum) fail(wrong, name, "pixels");
}

/* The vector row runs once per 16 pixels of every 4:2:2 and 4:2:0 block, and the check says so only then. */
static bool vector_row_used(uint32_t calls, const frame_t &frame)
{
    uint32_t rows = static_cast<uint32_t>((frame.height + frame.block_height - 1) / frame.block_height * frame.block_height);
    return calls == static_cast<uint32_t>((frame.width + 15) / 16) * rows;
}

static void check_layout(const char *name, const uint8_t *jpeg, size_t length, const frame_t &frame)
{
    bool common = (frame.width == 320 && frame.height == 240) || (frame.width == 480 && frame.height == 264)
                  || (frame.width == 480 && frame.height == 480);
    if (!common || strncmp(name, "generated_", 10)) return;
    bool covered = strstr(name, "_420_") || strstr(name, "_422_");
    s_row_calls = 0;
    bool taken = product_decode(jpeg, length, harness.our_pixels);
    harness.layouts++;
    if (!taken || (covered ? !vector_row_used(s_row_calls, frame) : s_row_calls != 0)) {
        printf("@@CALLS %s %u\n", name, static_cast<unsigned>(s_row_calls));
        fail(&harness.layout_wrong, name, "vector row calls");
    }
}

static void compare_picture(const entry_t &entry, const uint8_t *jpeg)
{
    frame_t frame = frame_of(jpeg, entry.length);
    picture_hash ours = ours_decode(jpeg, entry.length, NULL);
    harness.pictures++;
    if (entry.kind == REFUSE) {
        if (ours.whole) fail(&harness.whole_wrong, entry.name, "not refused");
        return;
    }
    picture_hash plain = plain_decode(harness.plain, jpeg, entry.length, NULL);
    unsigned *wrong = entry.kind == CORRUPT ? &harness.corrupt_wrong : &harness.whole_wrong;
    if (!same(ours, plain)) fail(wrong, entry.name, "block by block");
    harness.corrupt += entry.kind == CORRUPT;
    if (!frame.width || !frame.height || frame.width > WIDTH_MAX || frame.height > HEIGHT_MAX) return;
    if (entry.kind == CORRUPT) {
        compare_product(entry.name, jpeg, entry.length, frame, plain, false, wrong);
        return;
    }
    compare_framebuffers(entry.name, jpeg, entry.length, frame);
    compare_product(entry.name, jpeg, entry.length, frame, plain, entry.taken, wrong);
    check_layout(entry.name, jpeg, entry.length, frame);
}

/* A decode that must not use the vector row (its rows are 200 bytes apart): the check has to say so. */
static unsigned check_control(const uint8_t *jpeg, size_t length)
{
    frame_t frame = frame_of(jpeg, length);
    s_row_calls = 0;
    ours_decode(jpeg, length, harness.our_pixels);
    printf("@@CONTROLCALLS %u\n", static_cast<unsigned>(s_row_calls));
    return vector_row_used(s_row_calls, frame) ? 1 : 0;
}

/* A part of the library's two corruption loops over its tulips: the product's pixels, where it takes one, are the
 * reference's. */
static void corrupt_loops(const uint8_t *tulips, size_t length)
{
    uint8_t *bytes = static_cast<uint8_t *>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM));
    frame_t frame = frame_of(tulips, length);
    uint32_t state = 1;
    for (int round = 0; round < 70; round++) {
        memcpy(bytes, tulips, length);
        if (round < 50) {
            bytes[round * 40] = static_cast<uint8_t>(~bytes[round * 40]);
        } else {
            for (int spot = 0; spot < 2; spot++) {
                state ^= state << 13, state ^= state >> 17, state ^= state << 5;
                bytes[state % length] = static_cast<uint8_t>(state >> 24);
            }
        }
        harness.corrupt++;
        if (!product_decode(bytes, length, harness.our_pixels)) continue;
        harness.corrupt_taken++;
        uint32_t ours = hash_of_pixels(harness.our_pixels, frame.width, frame.height);
        picture_hash plain = plain_decode(harness.plain, bytes, length, NULL);
        if (!plain.whole || plain.sum != ours) fail(&harness.corrupt_wrong, "corruption loop", "pixels");
        if (round % 8 == 0) vTaskDelay(1);
    }
    heap_caps_free(bytes);
}

static void run(void *argument)
{
    size_t frame_bytes = static_cast<size_t>(WIDTH_MAX + 32) * (HEIGHT_MAX + 32) * sizeof(uint16_t);
    harness.ours = heap_caps_malloc(sizeof(JPEGDEC), MALLOC_CAP_SPIRAM);
    harness.plain = heap_caps_malloc(plain_decoder_bytes(), MALLOC_CAP_SPIRAM);
    harness.our_pixels = static_cast<uint16_t *>(heap_caps_aligned_alloc(16, frame_bytes, MALLOC_CAP_SPIRAM));
    harness.plain_pixels = static_cast<uint16_t *>(heap_caps_aligned_alloc(16, frame_bytes, MALLOC_CAP_SPIRAM));
    if (!harness.ours || !harness.plain || !harness.our_pixels || !harness.plain_pixels) {
        printf("@@FAIL no memory\n@@END\n");
        vTaskSuspend(NULL);
    }
    uint32_t count;
    memcpy(&count, blob_start, sizeof count);
    unsigned control_wrong = 1;
    for (uint32_t index = 0; index < count; index++) {
        entry_t entry;
        memcpy(&entry, blob_start + sizeof count + index * sizeof entry, sizeof entry);
        const uint8_t *jpeg = blob_start + entry.offset;
        compare_picture(entry, jpeg);
        if (!strcmp(entry.name, CONTROL_NAME)) control_wrong = check_control(jpeg, entry.length);
        if (!strcmp(entry.name, "tulips")) corrupt_loops(jpeg, entry.length);
        vTaskDelay(1);
    }
    printf("@@WHOLE pictures %u framebuffers %u product %u wrong %u\n", harness.pictures, harness.framebuffers, harness.taken, harness.whole_wrong);
    printf("@@VECTOR layouts %u wrong %u\n", harness.layouts, harness.layout_wrong);
    printf("@@CONTROL wrong %u\n", control_wrong);
    printf("@@CORRUPT inputs %u taken %u wrong %u\n", harness.corrupt, harness.corrupt_taken, harness.corrupt_wrong);
    check_vector_row();
    printf("@@END\n");
    fflush(stdout);
    vTaskSuspend(NULL);
}

extern "C" void app_main(void)
{
    xTaskCreatePinnedToCore(run, "run", 24576, NULL, 5, NULL, 0);
}
