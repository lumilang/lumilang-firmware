/* @req SEC-2. main() for an LLVMFuzzerTestOneInput built without libFuzzer: each seed file, then fixed mutations of it. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);   // namecheck: ok libFuzzer's name

#define ROOM 8192

static uint32_t s_random = 2463534242u;   /* fixed: a failure repeats */

static size_t below(size_t bound)
{
    s_random ^= s_random << 13;
    s_random ^= s_random >> 17;
    s_random ^= s_random << 5;
    return bound ? s_random % bound : 0;
}

/* One change: a byte, a piece cut out or doubled, the end cut off, or a word that parsers trip on put in. */
static size_t mutate(uint8_t *data, size_t size)
{
    static const char *const WORDS[] = {"%", "%00", "%4", "<", ">", "&", "&#x;", "\"", "'", "=", ",", ":", " ", "\n", "\r\n",
                                        "\\", "{", "}", "\xc3", "\xff", "-1", "4294967296", "http://", "setup "};
    size_t at = below(size + 1), span = below(size - at + 1);
    switch (below(5)) {
    case 0:
        if (at < size) data[at] = (uint8_t) below(256);
        return size;
    case 1:
        memmove(data + at, data + at + span, size - at - span);
        return size - span;
    case 2:
        if (size + span > ROOM) return size;
        memmove(data + at + span, data + at, size - at);
        return size + span;
    case 3:
        return at;
    default: {
        const char *word = WORDS[below(sizeof WORDS / sizeof *WORDS)];
        size_t length = strlen(word);
        if (size + length > ROOM) return size;
        memmove(data + at + length, data + at, size - at);
        memcpy(data + at, word, length);
        return size + length;
    }
    }
}

/* A copy of exactly `size` bytes, so a read past the input is the sanitizer's. */
static void run(const uint8_t *data, size_t size)
{
    uint8_t *exact = malloc(size ? size : 1);
    memcpy(exact, data, size);
    LLVMFuzzerTestOneInput(exact, size);
    free(exact);
}

int main(int count, char **arguments)
{
    static uint8_t seed[ROOM], changed[ROOM];
    long rounds = count > 2 ? strtol(arguments[1], NULL, 10) : 0, inputs = 0;
    for (int file_index = 2; file_index < count; file_index++) {
        FILE *file = fopen(arguments[file_index], "rb");
        if (!file) return 2;
        size_t size = fread(seed, 1, sizeof seed, file);
        fclose(file);
        run(seed, size);
        for (long round = 0; round < rounds; round++, inputs++) {
            memcpy(changed, seed, size);
            size_t length = size;
            for (size_t change = below(6) + 1; change; change--) length = mutate(changed, length);
            run(changed, length);
        }
        inputs++;
    }
    fprintf(stderr, "%ld inputs, clean\n", inputs);
    return inputs ? 0 : 2;
}
