/* @req AUD-2 @req AUD-5. Tab5 bench: the wake word on the microphones for a while, then the mute. Logs scores, levels and the task's stack mark only; no audio leaves this app. */
#include "bench_open.h"
#include "board_wakeword.h"
#include "board_wakeword_task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "wakeword_bench";

extern const uint8_t model_start[] asm("_binary_okay_nabu_tflite_start");
extern const uint8_t model_end[] asm("_binary_okay_nabu_tflite_end");

#define ARENA_BYTES 32768   /* okay_nabu's manifest says 26080; the arena the engine used is logged */

static void on_wake(void *context, const board_wakeword_event_t *event)
{
    board_audio_t *audio = context;
    ESP_LOGW(TAG, "WAKE WORD (mean score %u, peak %u of 255)", event->score_mean, event->score_peak);
    board_audio_play_chime(audio, CONFIG_BENCH_VOLUME);   /* capture pauses and resumes inside; the listener resets the engine after */
}

void app_main(void)
{
    board_audio_t *audio = bench_open_audio();
    if (!audio) {
        return;
    }
    uint8_t *arena = heap_caps_aligned_alloc(16, ARENA_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    board_wakeword_config_t engine_config = {.model = model_start, .model_bytes = (size_t) (model_end - model_start), .cutoff = 247, .window = 5,
                                             .quiet_after_ms = 1500, .arena = arena, .arena_bytes = ARENA_BYTES};
    board_wakeword_t *engine = arena ? board_wakeword_open(&engine_config) : NULL;
    if (!engine) {
        ESP_LOGE(TAG, "wake word engine did not start");
        return;
    }
    ESP_LOGI(TAG, "model %u bytes, arena used %u of %u, internal heap free %u", (unsigned) engine_config.model_bytes, (unsigned) board_wakeword_arena_used(engine),
             ARENA_BYTES, (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    board_audio_microphone_allow(audio, true);   /* a product asks the user; the bench is the user */
    board_wakeword_task_t *task = NULL;
    board_wakeword_task_config_t task_config = {.audio = audio, .engine = engine, .on_wake = on_wake, .on_wake_context = audio};
    if (board_audio_capture_start(audio) != ESP_OK || board_wakeword_task_start(&task_config, &task) != ESP_OK) {
        ESP_LOGE(TAG, "capture or the listener did not start");
        return;
    }
    for (int second = 0; second < CONFIG_BENCH_LISTEN_SECONDS; second++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_LOGI(TAG, "window peak %u", board_wakeword_peak(engine));
    }
    ESP_LOGI(TAG, "task stack high water mark: %u bytes free of 8192", (unsigned) board_wakeword_task_stack_unused(task));
    board_audio_microphone_mute(audio, true);
    ESP_LOGI(TAG, "muted: capture active %d, start refused %d", board_audio_capture_active(audio), board_audio_capture_start(audio) != ESP_OK);
    board_wakeword_task_stop(task);
    board_wakeword_close(engine);
    heap_caps_free(arena);
    board_audio_close(audio);
    ESP_LOGI(TAG, "done");
}
