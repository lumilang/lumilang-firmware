/* @req HW-185 - the JPEG codec call: esp_driver_jpeg on a chip that has one, a named refusal on one with no decoder. */
#include <string.h>

#include "image_decode_codec.h"

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if defined(ESP_PLATFORM) && defined(CONFIG_SOC_JPEG_DECODE_SUPPORTED)

#include "driver/jpeg_decode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define DECODE_TIMEOUT_MS 1000   /* a 1 MP picture decodes in tens of ms; this only bounds a stuck codec */

static const char *TAG = "image_decode";

image_decode_status_t image_decode_codec(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                         image_decoded_t *out)
{
    /* The engine lives for one picture: its descriptors and queue are internal RAM nothing else may need between pictures. */
    jpeg_decoder_handle_t engine = NULL;
    jpeg_decode_engine_cfg_t engine_config = { .timeout_ms = DECODE_TIMEOUT_MS };
    if (jpeg_new_decoder_engine(&engine_config, &engine) != ESP_OK) return IMAGE_DECODE_NO_MEMORY;

    /* The codec's DMA reads a cache-line-aligned PSRAM copy, so a caller's flash, stack or heap bytes all work. */
    jpeg_decode_memory_alloc_cfg_t input_config = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
    jpeg_decode_memory_alloc_cfg_t output_config = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
    size_t input_bytes = 0, output_bytes = 0;
    uint8_t *input = jpeg_alloc_decoder_mem(length, &input_config, &input_bytes);
    uint16_t *pixels = jpeg_alloc_decoder_mem((size_t) info->decoded_bytes, &output_config, &output_bytes);
    image_decode_status_t status = IMAGE_DECODE_NO_MEMORY;
    if (input && pixels) {
        memcpy(input, jpeg, length);
        jpeg_decode_cfg_t decode_config = {
            .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
            .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,   /* the driver's "small endian": the RGB setting came out byte-swapped on the Tab5 */
            .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
        };
        uint32_t produced = 0;
        esp_err_t result = jpeg_decoder_process(engine, &decode_config, input, (uint32_t) length, (uint8_t *) pixels,
                                                (uint32_t) output_bytes, &produced);
        if (result == ESP_OK && produced == info->decoded_bytes) {
            out->pixels = pixels;
            out->width = info->width;
            out->height = info->height;
            out->stride_pixels = info->stride_pixels;
            out->allocated_bytes = output_bytes;
            pixels = NULL;
            status = IMAGE_DECODE_OK;
        } else {
            ESP_LOGW(TAG, "codec refused the picture: %s, %u bytes made of %u expected", esp_err_to_name(result),
                     (unsigned) produced, (unsigned) info->decoded_bytes);
            status = IMAGE_DECODE_HARDWARE;
        }
    }
    heap_caps_free(input);
    heap_caps_free(pixels);
    jpeg_del_decoder_engine(engine);
    return status;
}

void image_decode_release(image_decoded_t *decoded)
{
    heap_caps_free(decoded->pixels);
    *decoded = (image_decoded_t) { 0 };
}

#elif !defined(CONFIG_IDF_TARGET_ESP32S3)   /* the esp32s3 unpacks in software: image_decode_soft.cpp */

image_decode_status_t image_decode_codec(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                         image_decoded_t *out)
{
    (void) jpeg; (void) length; (void) info; (void) out;
    return IMAGE_DECODE_NO_DECODER;
}

void image_decode_release(image_decoded_t *decoded)
{
    *decoded = (image_decoded_t) { 0 };
}

#endif
