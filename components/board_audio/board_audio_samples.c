/* @req AUD-1. See board_audio_samples.h. */
#include "board_audio_samples.h"

#include <math.h>

#define FADE_MS 10
#define HALF_TURN 3.14159265f

static int16_t clip16(float value)
{
    return (int16_t) (value > 32767.0f ? 32767.0f : value < -32768.0f ? -32768.0f : value);
}

void board_audio_tone_fill(int16_t *out, size_t first, size_t count, size_t total, unsigned rate_hz, unsigned hz, int amplitude)
{
    size_t fade = (size_t) rate_hz * FADE_MS / 1000;
    for (size_t at = 0; at < count; at++) {
        size_t index = first + at;
        if (index >= total) {
            out[at] = 0;
            continue;
        }
        size_t from_end = total - 1 - index;
        float envelope = index < fade ? (float) index / (float) fade : from_end < fade ? (float) from_end / (float) fade : 1.0f;
        /* The phase is taken modulo one cycle in integers first: a float sine of a large argument loses its low bits. */
        unsigned long long cycles = (unsigned long long) index * hz % rate_hz;
        out[at] = clip16((float) amplitude * envelope * sinf(2.0f * HALF_TURN * (float) cycles / (float) rate_hz));
    }
}

#define CHIME_NOTE_HZ_1 1318u   /* E6 */
#define CHIME_NOTE_HZ_2 1046u   /* C6 */
#define CHIME_SECOND_NOTE_MS 200
#define CHIME_TOTAL_MS 600

size_t board_audio_chime_length(unsigned rate_hz)
{
    return (size_t) rate_hz * CHIME_TOTAL_MS / 1000;
}

/* One note's sample: a 4 ms attack, then a decay, with the second harmonic at a fifth of the amplitude for the bell's edge. */
static float note(unsigned long long index, unsigned rate_hz, unsigned hz)
{
    float seconds = (float) index / (float) rate_hz;
    float attack = seconds < 0.004f ? seconds / 0.004f : 1.0f;
    unsigned long long first = index * hz % rate_hz, second = index * 2 * hz % rate_hz;
    float wave = sinf(2.0f * HALF_TURN * (float) first / (float) rate_hz) + 0.2f * sinf(2.0f * HALF_TURN * (float) second / (float) rate_hz);
    return attack * expf(-seconds * 7.0f) * wave;
}

void board_audio_chime_fill(int16_t *out, size_t first, size_t count, unsigned rate_hz)
{
    size_t switch_at = (size_t) rate_hz * CHIME_SECOND_NOTE_MS / 1000, total = board_audio_chime_length(rate_hz);
    for (size_t at = 0; at < count; at++) {
        size_t index = first + at;
        float value = index >= total ? 0.0f : note(index, rate_hz, CHIME_NOTE_HZ_1);
        if (index >= switch_at && index < total) {
            value += note(index - switch_at, rate_hz, CHIME_NOTE_HZ_2);
        }
        float tail = index + 64 > total && index < total ? (float) (total - index) / 64.0f : 1.0f;
        out[at] = clip16(value * 14000.0f * tail);
    }
}

void board_audio_tdm_mix(const int16_t *frames, size_t frame_count, int slots, int first, int second, int16_t *mono)
{
    for (size_t frame = 0; frame < frame_count; frame++) {
        const int16_t *slot = frames + frame * (size_t) slots;
        mono[frame] = second >= 0 ? (int16_t) (((int) slot[first] + (int) slot[second]) / 2) : slot[first];
    }
}

void board_audio_to_stereo(const int16_t *mono, size_t count, int16_t *stereo)
{
    for (size_t at = count; at-- > 0;) {   /* backwards, so mono and stereo may share a buffer */
        stereo[at * 2] = stereo[at * 2 + 1] = mono[at];
    }
}

void board_audio_to_dac(const int16_t *stereo, size_t count, uint8_t *codes)
{
    for (size_t frame = 0; frame < count; frame++) {
        codes[frame] = (uint8_t) (((int) stereo[frame * 2] + 32768) >> 8);
    }
}

void board_audio_downsampler_reset(board_audio_downsampler_t *downsampler)
{
    /* Hamming-windowed sinc, cut-off 7 kHz at 48 kHz, in Q15 and scaled to unity gain at DC. */
    const int centre = (BOARD_AUDIO_DOWNSAMPLE_TAPS - 1) / 2;
    float sum = 0.0f, ideal[BOARD_AUDIO_DOWNSAMPLE_TAPS];
    const float cut = 7000.0f / 48000.0f;
    for (int tap = 0; tap < BOARD_AUDIO_DOWNSAMPLE_TAPS; tap++) {
        float offset = (float) (tap - centre), argument = 2.0f * HALF_TURN * cut * offset;
        float window = 0.54f - 0.46f * cosf(2.0f * HALF_TURN * (float) tap / (float) (BOARD_AUDIO_DOWNSAMPLE_TAPS - 1));
        ideal[tap] = (offset == 0.0f ? 2.0f * cut : sinf(argument) / (HALF_TURN * offset)) * window;
        sum += ideal[tap];
    }
    for (int tap = 0; tap < BOARD_AUDIO_DOWNSAMPLE_TAPS; tap++) {
        downsampler->coefficient[tap] = (int32_t) lroundf(ideal[tap] / sum * 32768.0f);
        downsampler->history[tap] = 0;
    }
    downsampler->head = downsampler->phase = 0;
}

size_t board_audio_downsample_three(board_audio_downsampler_t *downsampler, const int16_t *in, size_t count, int16_t *out)
{
    size_t produced = 0;
    for (size_t at = 0; at < count; at++) {
        downsampler->history[downsampler->head] = in[at];
        downsampler->head = (downsampler->head + 1) % BOARD_AUDIO_DOWNSAMPLE_TAPS;
        if (++downsampler->phase < 3) {
            continue;
        }
        downsampler->phase = 0;
        int64_t accumulator = 0;
        for (int tap = 0; tap < BOARD_AUDIO_DOWNSAMPLE_TAPS; tap++) {
            int slot = (downsampler->head + BOARD_AUDIO_DOWNSAMPLE_TAPS - 1 - tap) % BOARD_AUDIO_DOWNSAMPLE_TAPS;   /* newest first */
            accumulator += (int64_t) downsampler->coefficient[tap] * downsampler->history[slot];
        }
        accumulator >>= 15;
        out[produced++] = (int16_t) (accumulator > 32767 ? 32767 : accumulator < -32768 ? -32768 : accumulator);
    }
    return produced;
}
