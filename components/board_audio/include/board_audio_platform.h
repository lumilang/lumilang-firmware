/* @req AUD-1 @req AUD-7. What the layer takes from the chip (register buses, I2S port, amplifier, lock): board_audio_esp.c supplies them, the host test fakes. */
#pragma once

#include "audio_codec_ctrl_if.h"
#include "audio_codec_data_if.h"
#include "board_audio.h"

typedef struct {
    void *context;
    /* The register bus of the part at 7-bit `address`, NULL when nothing answers there. The layer deletes it. */
    const audio_codec_ctrl_if_t *(*control_open)(void *context, int address);
    /* One object for both I2S directions, heap-allocated: the layer deletes it before `close`. */
    const audio_codec_data_if_t *data;
    esp_err_t (*amplifier_set)(void *context, bool on);
    /* The microphone's power switch; on returns once the microphone is up. Called only when the wiring names one. */
    esp_err_t (*microphone_power_set)(void *context, bool on);
    void (*lock)(void *context);
    void (*unlock)(void *context);
    /* Whatever else the platform holds (channels, bus, expander, the lock itself), given back once. */
    void (*close)(void *context);
} board_audio_platform_t;

/* ESP_ERR_INVALID_ARG leaves `platform` with the caller; any other result hands it to the layer, which closes it; NOT_FOUND when a part does not answer. */
esp_err_t board_audio_open_on(const board_audio_config_t *config, const board_audio_platform_t *platform, board_audio_t **out);
