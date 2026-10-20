/* @req AUD-3. What the user chose about the microphones, kept across a reboot, and what the screen and Home Assistant may be told. Plain C. */
#pragma once

#include <stdbool.h>

typedef struct {
    bool allowed;   /* the user turned microphones on at all; off until they do */
    bool muted;     /* the privacy mute */
} board_audio_privacy_saved_t;

typedef enum {
    BOARD_AUDIO_PRIVACY_NOTHING_STORED,
    BOARD_AUDIO_PRIVACY_STORED,
    BOARD_AUDIO_PRIVACY_UNREADABLE,   /* something is stored and cannot be trusted */
} board_audio_privacy_load_t;

/* The panel's persistence; the component names no storage API, so NVS lives behind this. NULL store: nothing survives a reboot, for a bench only. */
typedef struct {
    void *context;
    board_audio_privacy_load_t (*load)(void *context, board_audio_privacy_saved_t *saved);
    void (*save)(void *context, const board_audio_privacy_saved_t *saved);
} board_audio_privacy_store_t;

typedef enum {
    BOARD_AUDIO_PRIVACY_OFF,         /* microphones not allowed */
    BOARD_AUDIO_PRIVACY_MUTED,
    BOARD_AUDIO_PRIVACY_IDLE,        /* allowed and unmuted, not capturing */
    BOARD_AUDIO_PRIVACY_LISTENING,   /* the ADC runs: the sign the screen must show */
} board_audio_privacy_state_t;

/* The choices at boot: the stored ones; the setup line's `allowed_at_start` when nothing is stored; off and muted when what is stored cannot be read. */
board_audio_privacy_saved_t board_audio_privacy_initial(board_audio_privacy_load_t loaded, board_audio_privacy_saved_t stored, bool allowed_at_start);
board_audio_privacy_state_t board_audio_privacy_state_of(board_audio_privacy_saved_t choices, bool capturing);
/* The retained payload of the state topic: "off", "muted", "idle" or "listening". */
const char *board_audio_privacy_state_name(board_audio_privacy_state_t state);
/* A wake event may leave the device only while the microphones are allowed and unmuted; it carries a word and a score, never audio, and is not retained. */
bool board_audio_privacy_event_allowed(board_audio_privacy_state_t state);
