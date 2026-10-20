/* @req AUD-1 @req AUD-3. Capture and playback; optional, no image links it by default; nothing here touches the network or keeps audio. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_audio_config.h"
#include "board_audio_privacy.h"
#include "board_audio_samples.h"
#include "esp_err.h"

#define BOARD_AUDIO_CAPTURE_HZ 16000   /* what capture_read hands back, and what the wake word engine takes */

typedef struct board_audio_state board_audio_t;

/* Called with true before the first microphone sample can exist and with false after the last: the mic-live indicator hook; must not block. */
typedef void (*board_audio_indicator_t)(void *context, bool capturing);

typedef struct {
    const board_audio_wiring_t *wiring;
    board_audio_indicator_t     indicator;
    void                       *indicator_context;
    const board_audio_privacy_store_t *store;   /* the user's choices across a reboot; copied, NULL for a bench */
} board_audio_config_t;

void board_audio_close(board_audio_t *audio);

/* Microphones on. ESP_ERR_NOT_ALLOWED until the user allowed them and while muted. */
esp_err_t board_audio_capture_start(board_audio_t *audio);
void board_audio_capture_stop(board_audio_t *audio);
bool board_audio_capture_active(const board_audio_t *audio);
/* `count` mono 16 kHz samples (the two microphones averaged); read and play from one task, or a play closes the ADC under a read in flight. */
esp_err_t board_audio_capture_read(board_audio_t *audio, int16_t *mono, size_t count);

/* The privacy mute: stops capture, powers the ADC down, refuses capture_start until lifted, and is saved; software only, the Tab5 has no microphone switch. */
void board_audio_microphone_mute(board_audio_t *audio, bool muted);
bool board_audio_microphone_muted(const board_audio_t *audio);
/* The user turning microphones on at all, saved; off stops capture. Nothing else grants it: not a message, not a plugin. */
void board_audio_microphone_allow(board_audio_t *audio, bool allowed);
bool board_audio_microphone_allowed(const board_audio_t *audio);
/* What the screen shows and the retained state topic says; changes with mute, allow, capture_start and capture_stop. */
board_audio_privacy_state_t board_audio_privacy_state(const board_audio_t *audio);

/* Blocking mono playback at the wiring's rate, volume 0-100, amplifier on for the call only; running capture pauses for it (one I2S port) and resumes. */
esp_err_t board_audio_play(board_audio_t *audio, const int16_t *mono, size_t count, int volume);
esp_err_t board_audio_play_tone(board_audio_t *audio, unsigned hz, unsigned milliseconds, int volume);
esp_err_t board_audio_play_chime(board_audio_t *audio, int volume);
