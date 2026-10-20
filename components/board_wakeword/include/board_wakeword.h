/* @req AUD-2 @req AUD-3. A streaming wake-word model (microWakeWord on TensorFlow Lite Micro) over 16 kHz mono samples; no I/O, hands back scores, never samples. */
#pragma once
/* C++ includes this inside extern "C". */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_WAKEWORD_RATE_HZ 16000
#define BOARD_WAKEWORD_STEP_MS 30   /* one inference per three 10 ms feature slices */

typedef struct board_wakeword board_wakeword_t;

typedef struct {
    const uint8_t *model;          /* a microWakeWord v2 .tflite that must outlive the engine and come from the build: the flatbuffer is not verified */
    size_t         model_bytes;
    uint8_t        cutoff;         /* the window's mean score (0-255) must exceed this: the manifest's probability_cutoff * 255 */
    int            window;         /* inference results averaged, at most BOARD_WAKEWORD_WINDOW_MAX */
    int            quiet_after_ms;  /* quiet time after a detection */
    uint8_t       *arena;          /* the model's tensors; the manifest's tensor_arena_size is the least that is tried */
    size_t         arena_bytes;
} board_wakeword_config_t;

#define BOARD_WAKEWORD_WINDOW_MAX 16

typedef struct {
    uint8_t score_mean;   /* the window's mean at the detection */
    uint8_t score_peak;   /* the largest single score in it */
} board_wakeword_event_t;

/* NULL when the model is not a streaming int8 model of 40 features, or the arena is too small. */
board_wakeword_t *board_wakeword_open(const board_wakeword_config_t *config);
void board_wakeword_close(board_wakeword_t *engine);
/* Forget the audio and the scores heard so far (after a mute, a playback, a source change). */
void board_wakeword_reset(board_wakeword_t *engine);
/* `count` samples fed; true when a detection came up in them, filled into `event`. Any count may be fed, so a 20 ms DMA block is fine. */
bool board_wakeword_feed(board_wakeword_t *engine, const int16_t *samples, size_t count, board_wakeword_event_t *event);
/* The largest window mean since open or reset, whether or not it passed the cutoff: what the host test sweeps its thresholds over. */
uint8_t board_wakeword_peak(const board_wakeword_t *engine);
/* Bytes of the arena the model took after allocation, for sizing it. */
size_t board_wakeword_arena_used(const board_wakeword_t *engine);
