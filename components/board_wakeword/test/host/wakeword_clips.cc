/* @req AUD-2. Runs the wake-word engine over 16 kHz mono 16-bit WAV files, each as one stream after LEAD_MS of faint room noise, and prints a row per file:
 * detections, the first one's time and the largest window mean (0-255). Host only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
#include "board_wakeword.h"
}

#define CHUNK_SAMPLES 320   /* 20 ms: what an I2S DMA block of the firmware is */

static uint8_t *file_read(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    *size = (size_t) ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = (uint8_t *) malloc(*size + 1);
    size_t got = data ? fread(data, 1, *size, file) : 0;
    fclose(file);
    if (got != *size) {
        free(data);
        return NULL;
    }
    return data;
}

/* The data chunk of a canonical 16 kHz mono 16-bit WAV, else NULL. */
static const int16_t *wav_samples(const uint8_t *wav, size_t size, size_t *count)
{
    if (size < 44 || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4)) {
        return NULL;
    }
    for (size_t at = 12; at + 8 <= size;) {
        uint32_t length = (uint32_t) wav[at + 4] | (uint32_t) wav[at + 5] << 8 | (uint32_t) wav[at + 6] << 16 | (uint32_t) wav[at + 7] << 24;
        if (!memcmp(wav + at, "fmt ", 4)) {
            uint16_t channels = (uint16_t) (wav[at + 10] | wav[at + 11] << 8);
            uint32_t rate = (uint32_t) wav[at + 12] | (uint32_t) wav[at + 13] << 8 | (uint32_t) wav[at + 14] << 16;
            uint16_t bits = (uint16_t) (wav[at + 22] | wav[at + 23] << 8);
            if (channels != 1 || rate != BOARD_WAKEWORD_RATE_HZ || bits != 16) {
                return NULL;
            }
        } else if (!memcmp(wav + at, "data", 4)) {
            *count = (at + 8 + length > size ? size - at - 8 : length) / 2;
            return (const int16_t *) (wav + at + 8);
        }
        at += 8 + length + (length & 1);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: %s MODEL.tflite CUTOFF(0-255) WINDOW ARENA_BYTES LEAD_MS FILE.wav...\n", argv[0]);
        return 2;
    }
    size_t model_bytes = 0;
    uint8_t *model = file_read(argv[1], &model_bytes);
    size_t arena_bytes = (size_t) atol(argv[4]);
    uint8_t *arena = (uint8_t *) aligned_alloc(16, arena_bytes);
    if (!model || !arena) {
        fprintf(stderr, "model or arena unavailable\n");
        return 2;
    }
    board_wakeword_config_t config = {model, model_bytes, (uint8_t) atoi(argv[2]), atoi(argv[3]), 1500, arena, arena_bytes};
    board_wakeword_t *engine = board_wakeword_open(&config);
    if (!engine) {
        fprintf(stderr, "the engine refused the model or the %zu byte arena\n", arena_bytes);
        return 2;
    }
    printf("arena_used\t%zu\n", board_wakeword_arena_used(engine));
    size_t lead = (size_t) atol(argv[5]) * BOARD_WAKEWORD_RATE_HZ / 1000;
    for (int index = 6; index < argc; index++) {
        size_t size = 0, count = 0;
        uint8_t *wav = file_read(argv[index], &size);
        const int16_t *samples = wav ? wav_samples(wav, size, &count) : NULL;
        if (!samples) {
            fprintf(stderr, "%s: not a 16 kHz mono 16-bit WAV\n", argv[index]);
            return 2;
        }
        board_wakeword_reset(engine);
        int detections = 0;
        long first_ms = -1;
        unsigned noise = 12345;   /* a fixed linear congruential sequence, about -60 dBFS: the room before the word */
        for (size_t at = 0; at < lead + count; at += CHUNK_SAMPLES) {
            int16_t room[CHUNK_SAMPLES];
            size_t chunk = lead + count - at < CHUNK_SAMPLES ? lead + count - at : CHUNK_SAMPLES;
            const int16_t *block = room;
            for (size_t sample = 0; sample < chunk && at + sample < lead; sample++) {
                noise = noise * 1103515245u + 12345u;
                room[sample] = (int16_t) ((int) (noise >> 16 & 63) - 32);
            }
            if (at + chunk > lead) {   /* the block holds the clip's start: take the room up to it and the clip after */
                size_t room_samples = at < lead ? lead - at : 0;
                for (size_t sample = room_samples; sample < chunk; sample++) {
                    room[sample] = samples[at + sample - lead];
                }
            }
            board_wakeword_event_t event;
            if (board_wakeword_feed(engine, block, chunk, &event)) {
                first_ms = first_ms < 0 ? (long) (at * 1000 / BOARD_WAKEWORD_RATE_HZ) : first_ms;
                detections++;
            }
        }
        printf("%s\t%d\t%ld\t%u\t%zu\n", argv[index], detections, first_ms, board_wakeword_peak(engine),
               (lead + count) * 1000 / BOARD_WAKEWORD_RATE_HZ);
        free(wav);
    }
    board_wakeword_close(engine);
    return 0;
}
