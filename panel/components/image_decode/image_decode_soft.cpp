/* @req HW-282. The software decoder of a chip with no codec: JPEGDEC (deps/jpegdec.json, Apache-2.0, patched by us),
 * compiled here so its C++ stays behind C functions. */
#include "image_decode.h"

#include <new>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#if defined(ALLOWS_UNALIGNED) && defined(__XTENSA__)
#include <xtensa/config/core-isa.h>
static_assert(XCHAL_UNALIGNED_LOAD_HW && XCHAL_UNALIGNED_STORE_HW, "JPEGDEC reads words at odd addresses");
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "JPEGDEC.cpp"
#pragma GCC diagnostic pop

namespace {

struct rows_target {
    uint16_t *pixels;
    int width, height;
};

/* The decoder hands over whole blocks: clipped here, so no stream can make it write past the picture. */
int copy_block(JPEGDRAW *block)
{
    const rows_target *target = static_cast<const rows_target *>(block->pUser);
    int columns = target->width - block->x < block->iWidthUsed ? target->width - block->x : block->iWidthUsed;
    if (columns <= 0 || block->x < 0 || block->y < 0) return 1;
    for (int row = 0; row < block->iHeight && block->y + row < target->height; row++) {
        memcpy(target->pixels + static_cast<size_t>(block->y + row) * target->width + block->x,
               block->pPixels + static_cast<size_t>(row) * block->iWidth, static_cast<size_t>(columns) * sizeof(uint16_t));
    }
    return 1;
}

/* JPEGDEC reads past its window or tables for odd headers, so it gets only a plain baseline one, with no APP1 (EXIF). */
bool header_is_plain(const uint8_t *jpeg, size_t length)
{
    const size_t table_segment_max = 1000;
    unsigned components = 0;
    uint8_t component_ids[3] = {};
    if (length < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8) return false;
    for (size_t at = 2; at + 4 <= length;) {
        if (jpeg[at] != 0xFF) return false;
        unsigned marker = jpeg[at + 1];
        size_t segment = static_cast<size_t>(jpeg[at + 2]) << 8 | jpeg[at + 3];
        if (segment < 2 || at + 2 + segment > length) return false;
        const uint8_t *body = jpeg + at + 4;
        size_t left = segment - 2;
        if (marker == 0xDB) {   /* quantisation tables */
            if (segment > table_segment_max) return false;
            while (left) {
                size_t table = body[0] >> 4 ? 129 : 65;
                if ((body[0] >> 4) > 1 || (body[0] & 15) > 3 || left < table) return false;
                body += table, left -= table;
            }
        } else if (marker == 0xC4) {   /* Huffman tables */
            if (segment > table_segment_max) return false;
            while (left) {
                if (left < 17 || (body[0] >> 4) > 1 || (body[0] & 15) > 1) return false;
                size_t codes = 0, next = 0;
                for (int bits = 1; bits <= 16; bits++) {
                    codes += body[bits], next += body[bits];
                    /* more codes than a length holds: JPEGDEC writes its lookup tables past their end */
                    if (next > static_cast<size_t>(1) << bits) return false;
                    next <<= 1;
                }
                if (!codes || codes > 256 || left < 17 + codes) return false;
                body += 17 + codes, left -= 17 + codes;
            }
        } else if (marker == 0xC0) {   /* the baseline frame */
            if (components || left < 6 || body[0] != 8 || (body[5] != 1 && body[5] != 3) || left != 6u + 3u * body[5]) return false;
            components = body[5];
            for (unsigned component = 0; component < components; component++) {
                const uint8_t *entry = body + 6 + 3 * component;
                component_ids[component] = entry[0];
                bool sampled = component ? entry[1] == 0x11 : entry[1] == 0x11 || entry[1] == 0x21 || entry[1] == 0x22;
                if (!sampled || entry[2] > 3) return false;
            }
        } else if (marker == 0xDD) {   /* restart interval */
            if (segment != 4) return false;
        } else if (marker == 0xDA) {   /* the scan, all components in one */
            if (!components || left != 4u + 2u * components || body[0] != components) return false;
            for (unsigned component = 0; component < components; component++) {
                const uint8_t *entry = body + 1 + 2 * component;
                if (entry[0] != component_ids[component] || (entry[1] >> 4) > 1 || (entry[1] & 15) > 1) return false;
            }
            const uint8_t *spectral = body + 1 + 2 * components;
            return spectral[0] == 0 && spectral[1] == 63 && spectral[2] == 0;
        } else if (marker != 0xE0 && (marker < 0xE2 || marker > 0xEF) && marker != 0xFE) {
            return false;
        }
        at += 2 + segment;
    }
    return false;
}

/* A cut picture still unpacks in part, so a whole one ends with the end marker, zero padding aside. */
bool has_end_marker(const uint8_t *jpeg, size_t length)
{
    while (length && !jpeg[length - 1]) length--;
    return length >= 2 && jpeg[length - 2] == 0xFF && jpeg[length - 1] == 0xD9;
}

void *external_memory(size_t bytes)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc_prefer(bytes, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
#else
    return malloc(bytes);
#endif
}

}   // namespace

extern "C" image_decode_status_t image_decode_jpeg_into(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                                        uint16_t *pixels)
{
    if (!has_end_marker(jpeg, length)) return IMAGE_DECODE_NOT_JPEG;
    if (!header_is_plain(jpeg, length)) return IMAGE_DECODE_UNSUPPORTED;
    void *memory = external_memory(sizeof(JPEGDEC));
    if (!memory) return IMAGE_DECODE_NO_MEMORY;
    JPEGDEC *decoder = new (memory) JPEGDEC;
    rows_target target = { pixels, static_cast<int>(info->width), static_cast<int>(info->height) };
    bool whole = decoder->openRAM(const_cast<uint8_t *>(jpeg), static_cast<int>(length), copy_block)
                 /* the caller sized `pixels` from its own reading of the header */
                 && decoder->getWidth() == target.width && decoder->getHeight() == target.height;
    if (whole) {
        decoder->setPixelType(RGB565_LITTLE_ENDIAN);
        decoder->setUserPointer(&target);
        whole = decoder->decode(0, 0, 0) == 1;
    }
    free(memory);
    return whole ? IMAGE_DECODE_OK : IMAGE_DECODE_UNSUPPORTED;
}

extern "C" image_decode_status_t image_decode_codec(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                                    image_decoded_t *out)
{
    size_t bytes = static_cast<size_t>(info->width) * info->height * sizeof(uint16_t);
    uint16_t *pixels = static_cast<uint16_t *>(external_memory(bytes));
    if (!pixels) return IMAGE_DECODE_NO_MEMORY;
    image_decode_status_t status = image_decode_jpeg_into(jpeg, length, info, pixels);
    if (status != IMAGE_DECODE_OK) {
        free(pixels);
        return status;
    }
    *out = image_decoded_t{ pixels, info->width, info->height, info->width, bytes };
    return IMAGE_DECODE_OK;
}

extern "C" void image_decode_release(image_decoded_t *decoded)
{
    free(decoded->pixels);
    *decoded = image_decoded_t{};
}
