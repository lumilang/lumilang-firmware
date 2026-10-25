/* @req HW-185 - portable half: the header probe and the order of refusals; the codec call is image_decode_codec.c. */
#include "image_decode.h"

#include <string.h>

#include "image_decode_codec.h"

#define MARKER_IMAGE_START 0xD8
#define MARKER_IMAGE_END 0xD9
#define MARKER_SCAN_START 0xDA
#define MARKER_BASELINE_FRAME 0xC0
#define MARKER_PROGRESSIVE_FRAME 0xC2
#define SAMPLING_UNIT 8   /* pixels per sampling factor */

static unsigned be16(const uint8_t *bytes)
{
    return (unsigned) bytes[0] << 8 | bytes[1];
}

/* SOF kinds other than 0 and 2: C4 (DHT), C8 (JPG) and CC (DAC) share the range and are not frames. */
static bool is_other_frame_kind(unsigned marker)
{
    return marker >= 0xC1 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC && marker != MARKER_PROGRESSIVE_FRAME;
}

/* The frame header at `frame` (after its marker and length), `left` bytes remain. */
static image_decode_status_t read_frame(const uint8_t *frame, size_t left, image_jpeg_info_t *info)
{
    if (left < 6) return IMAGE_DECODE_NOT_JPEG;
    unsigned precision = frame[0], height = be16(frame + 1), width = be16(frame + 3), components = frame[5];
    if (precision != 8 || !width || !height) return IMAGE_DECODE_UNSUPPORTED;
    if (components != 1 && components != 3) return IMAGE_DECODE_UNSUPPORTED;
    if (left < 6 + 3 * (size_t) components) return IMAGE_DECODE_NOT_JPEG;
    unsigned factors = frame[7];   /* the first component's Hi<<4|Vi: the luma, which sets the block */
    if (factors != 0x11 && factors != 0x21 && factors != 0x22) return IMAGE_DECODE_UNSUPPORTED;
    unsigned across = factors >> 4, down = factors & 15;
    /* The codec refuses a picture whose area is not a multiple of 8. */
    if ((width * height) % 8) return IMAGE_DECODE_UNSUPPORTED;
    info->width = width;
    info->height = height;
    info->components = components;
    info->block_width = across * SAMPLING_UNIT;
    info->block_height = down * SAMPLING_UNIT;
    info->stride_pixels = (width + info->block_width - 1) / info->block_width * info->block_width;
    info->row_count = (height + info->block_height - 1) / info->block_height * info->block_height;
    info->decoded_bytes = (uint64_t) info->stride_pixels * info->row_count * 2;
    return IMAGE_DECODE_OK;
}

image_decode_status_t image_decode_probe(const uint8_t *jpeg, size_t length, image_jpeg_info_t *info)
{
    memset(info, 0, sizeof *info);
    if (length < 4 || jpeg[0] != 0xFF || jpeg[1] != MARKER_IMAGE_START) return IMAGE_DECODE_NOT_JPEG;
    size_t at = 2;
    while (at + 4 <= length) {
        if (jpeg[at] != 0xFF) return IMAGE_DECODE_NOT_JPEG;
        unsigned marker = jpeg[at + 1];
        if (marker == 0xFF) { at++; continue; }   /* fill byte before a marker */
        if (marker == MARKER_SCAN_START || marker == MARKER_IMAGE_END) return IMAGE_DECODE_NOT_JPEG;   /* scan data before any frame */
        unsigned segment = be16(jpeg + at + 2);
        if (segment < 2 || at + 2 + segment > length) return IMAGE_DECODE_NOT_JPEG;
        if (marker == MARKER_PROGRESSIVE_FRAME) return IMAGE_DECODE_PROGRESSIVE;
        if (is_other_frame_kind(marker)) return IMAGE_DECODE_UNSUPPORTED;
        if (marker == MARKER_BASELINE_FRAME) return read_frame(jpeg + at + 4, segment - 2, info);
        at += 2 + segment;
    }
    return IMAGE_DECODE_NOT_JPEG;
}

image_decode_status_t image_decode_jpeg(const uint8_t *jpeg, size_t length, size_t budget_bytes,
                                        image_decoded_t *out)
{
    memset(out, 0, sizeof *out);
    image_jpeg_info_t info;
    image_decode_status_t status = image_decode_probe(jpeg, length, &info);
    if (status != IMAGE_DECODE_OK) return status;
    if (info.decoded_bytes > budget_bytes) return IMAGE_DECODE_TOO_LARGE;
    return image_decode_codec(jpeg, length, &info, out);
}

const char *image_decode_status_text(image_decode_status_t status)
{
    switch (status) {
    case IMAGE_DECODE_OK: return "decoded";
    case IMAGE_DECODE_NOT_JPEG: return "not a JPEG";
    case IMAGE_DECODE_PROGRESSIVE: return "progressive JPEG, baseline only";
    case IMAGE_DECODE_UNSUPPORTED: return "JPEG kind the codec does not decode";
    case IMAGE_DECODE_TOO_LARGE: return "decoded picture over budget";
    case IMAGE_DECODE_NO_DECODER: return "no JPEG decoder on this chip";
    case IMAGE_DECODE_NO_MEMORY: return "no memory for the picture";
    case IMAGE_DECODE_HARDWARE: return "JPEG codec fault";
    }
    return "unknown";
}
