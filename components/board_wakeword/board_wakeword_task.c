/* @req AUD-2 @req AUD-5. See board_wakeword_task.h. Not compiled by the host test; the esp32p4 bench app is its tier. */
#include <stdlib.h>

#include "board_wakeword_listener.h"
#include "board_wakeword_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define BLOCK_SAMPLES 320            /* 20 ms at 16 kHz, one DMA block */
#define STACK_BYTES 8192             /* the P4's PIE kernels in esp-nn overflowed 3 KiB elsewhere; the bench logs the high-water mark that sizes this */
#define IDLE_MILLISECONDS 100

struct board_wakeword_task {
    board_wakeword_task_config_t config;
    SemaphoreHandle_t            left;
    TaskHandle_t                 handle;
    volatile bool                stopping;
};

static esp_err_t read_block(void *context, int16_t *mono, size_t count)
{
    return board_audio_capture_read(((board_wakeword_task_t *) context)->config.audio, mono, count);
}

static bool detect_block(void *context, const int16_t *mono, size_t count, board_wakeword_event_t *event)
{
    return board_wakeword_feed(((board_wakeword_task_t *) context)->config.engine, mono, count, event);
}

static void reset_engine(void *context)
{
    board_wakeword_reset(((board_wakeword_task_t *) context)->config.engine);
}

static board_audio_privacy_state_t read_state(void *context)
{
    return board_audio_privacy_state(((board_wakeword_task_t *) context)->config.audio);
}

static void deliver(void *context, const board_wakeword_event_t *event)
{
    const board_wakeword_task_config_t *config = &((board_wakeword_task_t *) context)->config;
    config->on_wake(config->on_wake_context, event);
}

static void listen(void *argument)
{
    board_wakeword_task_t *task = argument;
    const board_wakeword_listener_t listener = {.context = task, .read = read_block, .detect = detect_block, .reset = reset_engine, .state = read_state,
                                                .on_wake = deliver};
    int16_t block[BLOCK_SAMPLES];
    while (!task->stopping) {
        if (board_wakeword_listener_step(&listener, block, BLOCK_SAMPLES) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(IDLE_MILLISECONDS));   /* capture is off or muted */
        }
    }
    xSemaphoreGive(task->left);
    vTaskDelete(NULL);
}

esp_err_t board_wakeword_task_start(const board_wakeword_task_config_t *config, board_wakeword_task_t **out)
{
    if (!config || !config->audio || !config->engine || !config->on_wake || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    board_wakeword_task_t *task = calloc(1, sizeof *task);
    if (!task) {
        return ESP_ERR_NO_MEM;
    }
    task->config = *config;
    task->left = xSemaphoreCreateBinary();
    if (!task->left || xTaskCreate(listen, "wakeword", STACK_BYTES, task, 5, &task->handle) != pdPASS) {
        if (task->left) {
            vSemaphoreDelete(task->left);
        }
        free(task);
        return ESP_ERR_NO_MEM;
    }
    *out = task;
    return ESP_OK;
}

size_t board_wakeword_task_stack_unused(const board_wakeword_task_t *task)
{
    return uxTaskGetStackHighWaterMark(task->handle);
}

void board_wakeword_task_stop(board_wakeword_task_t *task)
{
    if (task) {
        task->stopping = true;
        xSemaphoreTake(task->left, portMAX_DELAY);
        vSemaphoreDelete(task->left);
        free(task);
    }
}
