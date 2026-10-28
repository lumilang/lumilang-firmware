/* @req HW-185 - see image_decode_selftest.h. */
#include "image_decode_selftest.h"

#ifdef PANEL_JPEG_SELFTEST

#include <stdio.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "image_decode.h"

extern const uint8_t fixture_start[] asm("_binary_baseline_420_40x24_jpg_start");
extern const uint8_t fixture_end[] asm("_binary_baseline_420_40x24_jpg_end");

#define SAMPLE_TOLERANCE 24   /* the Tab5 codec stretches contrast by about 14 either way (measured), beyond RGB565's own steps */
#define BUDGET_BYTES (64 * 1024)
#define REPORT_EVERY_MS 5000   /* the broker log sink starts after the selftest, so boot lines never reach it */
#define REPORTS 6

static const char *TAG = "jpeg_selftest";

static const struct { uint32_t x, y; uint8_t red, green, blue; } SAMPLES[] = {
    { 8, 8, 220, 30, 30 }, { 24, 8, 30, 200, 41 }, { 36, 8, 30, 41, 221 }, { 20, 20, 255, 255, 255 },
};

static bool near(int measured, int expected)
{
    return abs(measured - expected) <= SAMPLE_TOLERANCE;
}

static bool sample_matches(uint16_t raw, size_t sample)
{
    int red = (raw >> 11) << 3, green = ((raw >> 5) & 63) << 2, blue = (raw & 31) << 3;
    return near(red, SAMPLES[sample].red) && near(green, SAMPLES[sample].green) && near(blue, SAMPLES[sample].blue);
}

static esp_timer_handle_t s_report_timer;
static int s_reports_left = REPORTS;
static char s_report[192];

/* On the esp_timer task: the verdict again, REPORTS times, for a log sink that starts after boot. */
static void report_again(void *argument)
{
    (void) argument;
    ESP_LOGI(TAG, "%s", s_report);
    if (--s_reports_left <= 0) esp_timer_stop(s_report_timer);
}

static void report_repeat(void)
{
    const esp_timer_create_args_t timer = { .callback = report_again, .name = "jpeg_report" };
    if (esp_timer_create(&timer, &s_report_timer) == ESP_OK) esp_timer_start_periodic(s_report_timer, REPORT_EVERY_MS * 1000ULL);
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
    size_t swapped_matches = 0;
    uint16_t raw_samples[4];
    for (size_t sample = 0; sample < sizeof SAMPLES / sizeof SAMPLES[0]; sample++) {
        uint16_t raw = decoded.pixels[SAMPLES[sample].y * decoded.stride_pixels + SAMPLES[sample].x];
        bool match = sample_matches(raw, sample);
        raw_samples[sample] = raw;
        swapped_matches += sample_matches((uint16_t) ((raw << 8) | (raw >> 8)), sample);
        ESP_LOGI(TAG, "sample %u at %u,%u raw 0x%04x %s", (unsigned) sample, (unsigned) SAMPLES[sample].x,
                 (unsigned) SAMPLES[sample].y, raw, match ? "ok" : "WRONG");
        pass = pass && match;
    }
    ESP_LOGI(TAG, "%ux%u stride %u in %lld us, internal RAM dipped %u B during the decode", (unsigned) decoded.width,
             (unsigned) decoded.height, (unsigned) decoded.stride_pixels, (long long) microseconds,
             (unsigned) (internal_before - internal_low));
    ESP_LOGI(TAG, "RGB565 byte order: %s", pass ? "native" : swapped_matches == 4 ? "swapped" : "unknown");
    ESP_LOGI(TAG, "IMAGE_DECODE_SELFTEST: %s", pass ? "PASS" : "FAIL");
    snprintf(s_report, sizeof s_report, "IMAGE_DECODE_SELFTEST: %s %ux%u stride %u %lld us, internal dip %u B, byte order %s, raw 0x%04x 0x%04x 0x%04x 0x%04x",
             pass ? "PASS" : "FAIL", (unsigned) decoded.width, (unsigned) decoded.height, (unsigned) decoded.stride_pixels,
             (long long) microseconds, (unsigned) (internal_before - internal_low), pass ? "native" : swapped_matches == 4 ? "swapped" : "unknown",
             raw_samples[0], raw_samples[1], raw_samples[2], raw_samples[3]);
    image_decode_release(&decoded);
    report_repeat();
}

#endif
