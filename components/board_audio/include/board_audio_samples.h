/* @req AUD-1 @req AUD-9. Test tone, chime, TDM slot pick, 48 to 16 kHz step and the DAC codes: plain C over int16, no hardware, computed so they cost no flash. */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* Samples [first, first + count) of a `hz` sine `total` long with a 10 ms fade at both ends; `amplitude` is the peak, zeros past `total`. */
void board_audio_tone_fill(int16_t *out, size_t first, size_t count, size_t total, unsigned rate_hz, unsigned hz, int amplitude);

/* The chime: two falling notes (E6, then C6) with a bell-like decay, 0.6 s, peak about 50 % of full scale. */
size_t board_audio_chime_length(unsigned rate_hz);
void board_audio_chime_fill(int16_t *out, size_t first, size_t count, unsigned rate_hz);

/* `frame_count` frames of `slots` interleaved int16 into mono: slot `first` alone, or the mean of `first` and `second` (>= 0). */
void board_audio_tdm_mix(const int16_t *frames, size_t frame_count, int slots, int first, int second, int16_t *mono);

/* A mono sample duplicated into both channels of a stereo frame, for a speaker that hears the left only, and the left alone. */
void board_audio_to_stereo(const int16_t *mono, size_t count, int16_t *stereo);

/* The left channel of `count` stereo frames as the 8-bit unsigned codes a chip DAC takes, 128 the silent midpoint. */
void board_audio_to_dac(const int16_t *stereo, size_t count, uint8_t *codes);

#define BOARD_AUDIO_DOWNSAMPLE_TAPS 33
typedef struct {
    int32_t coefficient[BOARD_AUDIO_DOWNSAMPLE_TAPS];   /* Q15 */
    int16_t history[BOARD_AUDIO_DOWNSAMPLE_TAPS];
    int     head, phase;
} board_audio_downsampler_t;

void board_audio_downsampler_reset(board_audio_downsampler_t *downsampler);
/* 48 kHz in, 16 kHz out (a low-pass of about 7 kHz first); the number of output samples, about count / 3. State carries over calls. */
size_t board_audio_downsample_three(board_audio_downsampler_t *downsampler, const int16_t *in, size_t count, int16_t *out);
