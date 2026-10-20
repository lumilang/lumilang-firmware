/* @req AUD-2 @req AUD-3 @req AUD-4. One block of microphone audio through a detector to a wake callback: the hook a wake-source class adapts (arm starts it, disarm stops it). */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "board_audio_privacy.h"
#include "board_wakeword.h"
#include "esp_err.h"

typedef struct {
    void *context;
    esp_err_t (*read)(void *context, int16_t *mono, size_t count);   /* board_audio_capture_read */
    bool (*detect)(void *context, const int16_t *mono, size_t count, board_wakeword_event_t *event);   /* board_wakeword_feed */
    void (*reset)(void *context);                                    /* board_wakeword_reset */
    board_audio_privacy_state_t (*state)(void *context);             /* board_audio_privacy_state */
    void (*on_wake)(void *context, const board_wakeword_event_t *event);
} board_wakeword_listener_t;

/* Reads `count` samples into `block` and returns the read's error; a detection reaches `on_wake` only while the state allows an event, and the detector is reset after it either way. */
esp_err_t board_wakeword_listener_step(const board_wakeword_listener_t *listener, int16_t *block, size_t count);
