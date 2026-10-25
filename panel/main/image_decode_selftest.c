/* @req HW-185 - see image_decode_selftest.h. */
#include "image_decode_selftest.h"

#ifdef PANEL_JPEG_SELFTEST

#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "image_decode.h"

extern const uint8_t fixture_start[] asm("_binary_baseline_420_40x24_jpg_start");
extern const uint8_t fixture_end[] asm("_binary_baseline_420_40x24_jpg_end");

#define SAMPLE_TOLERANCE 12   /* RGB565 steps are 8 (red, blue) and 4 (green), plus the codec's own rounding */
#define BUDGET_BYTES (64 * 1024)

static const char *TAG = "jpeg_selftest";

static const struct { uint32_t x, y; uint8_t red, green, blue; } SAMPLES[] = {
    { 8, 8, 220, 30, 30 }, { 24, 8, 30, 200, 41 }, { 36, 8, 30, 41, 221 }, { 20, 20, 255, 255, 255 },
};

static bool near(int measured, int expected)
{
    return abs(measured - expected) <= SAMPLE_TOLERANCE;
}

void image_decode_selftest_run(void)
{
    image_decoded_t decoded;
    size_t internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    heap_caps_monitor_local_minimum_free_size_start();
    int64_t started = esp_timer_get_time();
    image_decode_status_t status = image_decode_jpeg(fixture_start, (size_t) (fixture_end - fixture_start), BUDGET_BYTES, &decoded);
    int64_t microseconds = esp_timer_get_time() - started;
    size_t internal_low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    heap_caps_monitor_local_minimum_free_size_stop();
    if (status == IMAGE_DECODE_NO_DECODER) {
        ESP_LOGI(TAG, "IMAGE_DECODE_SELFTEST: REFUSED %s", image_decode_status_text(status));
        return;
    }
    if (status != IMAGE_DECODE_OK) {
        ESP_LOGE(TAG, "IMAGE_DECODE_SELFTEST: FAIL %s", image_decode_status_text(status));
        return;
    }
    bool pass = decoded.width == 40 && decoded.height == 24 && decoded.stride_pixels == 48;
    for (size_t sample = 0; sample < sizeof SAMPLES / sizeof SAMPLES[0]; sample++) {
        uint16_t raw = decoded.pixels[SAMPLES[sample].y * decoded.stride_pixels + SAMPLES[sample].x];
        int red = (raw >> 11) << 3, green = ((raw >> 5) & 63) << 2, blue = (raw & 31) << 3;
        bool match = near(red, SAMPLES[sample].red) && near(green, SAMPLES[sample].green) && near(blue, SAMPLES[sample].blue);
        ESP_LOGI(TAG, "sample %u at %u,%u raw 0x%04x rgb %d,%d,%d %s", (unsigned) sample, (unsigned) SAMPLES[sample].x,
                 (unsigned) SAMPLES[sample].y, raw, red, green, blue, match ? "ok" : "WRONG");
        pass = pass && match;
    }
    ESP_LOGI(TAG, "%ux%u stride %u in %lld us, internal RAM dipped %u B during the decode", (unsigned) decoded.width,
             (unsigned) decoded.height, (unsigned) decoded.stride_pixels, (long long) microseconds,
             (unsigned) (internal_before - internal_low));
    image_decode_release(&decoded);
    ESP_LOGI(TAG, "IMAGE_DECODE_SELFTEST: %s", pass ? "PASS" : "FAIL");
}

#endif
