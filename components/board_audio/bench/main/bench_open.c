/* @req AUD-1. See bench_open.h. */
#include "bench_open.h"

#include "board_audio_esp.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "audio_bench";

static void indicator(void *context, bool capturing)
{
    (void) context;
    ESP_LOGW(TAG, "MICROPHONES %s", capturing ? "ON" : "OFF");
}

board_audio_t *bench_open_audio(void)
{
    board_audio_config_t config = {.indicator = indicator};
    board_audio_t *audio = NULL;
    if (board_audio_open_for_board(CONFIG_BENCH_BOARD, &config, NULL, &audio) != ESP_OK) {
        ESP_LOGE(TAG, "board_audio did not open for %s", CONFIG_BENCH_BOARD);
    }
    return audio;
}
