/* @req AUD-1. Tab5 bench: tone, chime, microphone levels, mute; logs levels only, built by hand, in no default image. */
#include <math.h>
#include <stdlib.h>

#include "board_audio.h"
#include "board_audio_esp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "audio_bench";

#define WINDOW_SAMPLES 320   /* 20 ms at 16 kHz */

static void indicator(void *context, bool capturing)
{
    (void) context;
    ESP_LOGW(TAG, "MICROPHONES %s", capturing ? "ON" : "OFF");   /* the screen's indicator in a product; here the log */
}

static void level_lines(board_audio_t *audio)
{
    int16_t block[WINDOW_SAMPLES];
    for (int second = 0; second < CONFIG_BENCH_LISTEN_SECONDS; second++) {
        double square_sum = 0;
        int peak = 0;
        for (int window = 0; window < 50; window++) {
            if (board_audio_capture_read(audio, block, WINDOW_SAMPLES) != ESP_OK) {
                ESP_LOGE(TAG, "capture read failed");
                return;
            }
            for (int sample = 0; sample < WINDOW_SAMPLES; sample++) {
                square_sum += (double) block[sample] * block[sample];
                peak = abs(block[sample]) > peak ? abs(block[sample]) : peak;
            }
        }
        ESP_LOGI(TAG, "microphone level rms %.0f, peak %d", sqrt(square_sum / (50.0 * WINDOW_SAMPLES)), peak);
    }
}

void app_main(void)
{
    const board_audio_wiring_t *wiring = board_audio_for_board("m5stack-tab5");
    board_audio_config_t config = {.wiring = wiring, .indicator = indicator};
    board_audio_t *audio = NULL;
    if (!wiring || board_audio_open(&config, NULL, &audio) != ESP_OK) {
        ESP_LOGE(TAG, "board_audio did not open");
        return;
    }
    board_audio_microphone_allow(audio, true);   /* a product asks the user; the bench is the user */
    ESP_LOGI(TAG, "tone 440 Hz, 800 ms");
    board_audio_play_tone(audio, 440, 800, CONFIG_BENCH_VOLUME);
    ESP_LOGI(TAG, "chime");
    board_audio_play_chime(audio, CONFIG_BENCH_VOLUME);
    if (board_audio_capture_start(audio) != ESP_OK) {
        ESP_LOGE(TAG, "capture did not start");
        return;
    }
    level_lines(audio);
    board_audio_microphone_mute(audio, true);
    ESP_LOGI(TAG, "muted: capture active %d, start refused %d", board_audio_capture_active(audio), board_audio_capture_start(audio) != ESP_OK);
    board_audio_microphone_mute(audio, false);
    board_audio_close(audio);
    ESP_LOGI(TAG, "done");
}
