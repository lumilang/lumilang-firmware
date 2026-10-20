/* @req AUD-2 @req AUD-5. The listener on a FreeRTOS task over a capture and an engine; the owner starts, mutes and stops capture, never this task. */
#pragma once

#include <stddef.h>

#include "board_audio.h"
#include "board_wakeword.h"

typedef struct board_wakeword_task board_wakeword_task_t;

typedef struct {
    board_audio_t *audio;
    board_wakeword_t *engine;
    void (*on_wake)(void *context, const board_wakeword_event_t *event);   /* runs on the task: a chime played here is fine, a long job is not */
    void *on_wake_context;
} board_wakeword_task_config_t;

/* The task reads while capture runs and waits while it does not. */
esp_err_t board_wakeword_task_start(const board_wakeword_task_config_t *config, board_wakeword_task_t **out);
/* The least stack the task has had free, in bytes: what sizes its stack (AUD-5), read from a boot. */
size_t board_wakeword_task_stack_unused(const board_wakeword_task_t *task);
/* Returns once the task has left; the engine and audio are the caller's to close. */
void board_wakeword_task_stop(board_wakeword_task_t *task);
