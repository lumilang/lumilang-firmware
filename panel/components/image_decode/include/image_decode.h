#pragma once
/* @req HW-185
 *
 * JPEG bytes to RGB565 pixels in PSRAM. Where the chip has a JPEG codec (the
 * ESP32-P4) Espressif's esp_driver_jpeg runs it; the ESP32-S3 unpacks in
 * software (HW-282); on any other chip the same call answers
 * IMAGE_DECODE_NO_DECODER, so a caller never gets a silent blank.
 * Never called from an interrupt; it blocks the calling task for the decode.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#ifdef CONFIG_IDF_TARGET_ESP32S3
#define IMAGE_DECODE_SOFTWARE 1   /* HW-282: no codec, unpacked by the CPU and its vector unit */
#endif

#if defined(IMAGE_DECODE_SOFTWARE) || defined(CONFIG_SOC_JPEG_DECODE_SUPPORTED)
#define IMAGE_DECODE_INTO 1   /* this chip unpacks a JPEG into a caller's buffer */
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IMAGE_DECODE_OK = 0,
    IMAGE_DECODE_NOT_JPEG,      /* no SOI, or no frame header in the bytes given */
    IMAGE_DECODE_PROGRESSIVE,   /* SOF2: the codec decodes baseline only */
    IMAGE_DECODE_UNSUPPORTED,   /* another SOF kind, precision, sampling or a size the codec refuses */
    IMAGE_DECODE_TOO_LARGE,     /* the decoded bytes exceed the caller's budget */
    IMAGE_DECODE_NO_DECODER,    /* this chip has no JPEG codec */
    IMAGE_DECODE_NO_MEMORY,     /* PSRAM or the engine's internal descriptors could not be had */
    IMAGE_DECODE_HARDWARE,      /* the codec reported a fault or timed out */
} image_decode_status_t;

typedef struct {
    uint32_t width;             /* the picture, in pixels */
    uint32_t height;
    uint32_t stride_pixels;     /* a codec's row: width rounded up to the sampling block */
    uint32_t row_count;         /* rows held: height rounded up the same way */
    unsigned components;        /* 1 gray, 3 colour */
    unsigned block_width;       /* pixels per MCU across: 8 or 16 */
    unsigned block_height;
    uint64_t decoded_bytes;     /* stride_pixels * row_count * 2 */
} image_jpeg_info_t;

typedef struct {
    uint16_t *pixels;           /* RGB565, cache-line aligned, PSRAM; image_decode_release() frees it */
    uint32_t width;             /* the picture; the pixels past it in a row are padding */
    uint32_t height;
    uint32_t stride_pixels;
    size_t allocated_bytes;
} image_decoded_t;

/* The size and sampling a JPEG header states, with no hardware. Refuses what the codec would. */
image_decode_status_t image_decode_probe(const uint8_t *jpeg, size_t length, image_jpeg_info_t *info);

/* Decodes into `out`. `budget_bytes` caps the PSRAM the pixels may take; over it, TOO_LARGE before any allocation. */
image_decode_status_t image_decode_jpeg(const uint8_t *jpeg, size_t length, size_t budget_bytes,
                                        image_decoded_t *out);

void image_decode_release(image_decoded_t *decoded);

/* One short phrase for a status, for a log line or a placeholder's reason. */
const char *image_decode_status_text(image_decode_status_t status);

#ifdef IMAGE_DECODE_INTO
/* The picture into the caller's `pixels`: `info->width` x `info->height`, rows unpadded, `info` as probe() gave it for
 * these bytes. A cut or unusual picture is refused; `pixels` may then be written in part. */
image_decode_status_t image_decode_jpeg_into(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                             uint16_t *pixels);
#endif

#ifdef __cplusplus
}
#endif
