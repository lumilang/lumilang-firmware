/* json_stream.c fed any bytes whole and in input-chosen heap chunks; the two passes must agree (json_stream.h).
 * @req PLG-59
 * @req SEC-2
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "json_stream.h"

static const char *const QUERY_PATHS[] = {
    ".device.modelName", ".device.PowerState", ".items[].id", ".[].id",
    ".[]", ".[][][]", ".a", ".a.b.c.d.e.f.g.h",
};
#define QUERY_PATH_COUNT (sizeof QUERY_PATHS / sizeof QUERY_PATHS[0])

/* What one pass reported: a running hash over every callback, and the end. */
typedef struct {
    uint64_t hash;
    size_t values;
    const char *scratch;
    size_t scratch_capacity;
} pass_record_t;

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    for (size_t offset = 0; offset < length; offset++) {
        hash = (hash ^ bytes[offset]) * 1099511628211u;
    }
    return hash;
}

static void record_value(void *context, size_t path_index, const char *data,
                         size_t length, bool truncated)
{
    pass_record_t *record = context;
    if (path_index >= QUERY_PATH_COUNT || data != record->scratch
        || length > record->scratch_capacity) {
        abort();
    }
    record->hash = hash_bytes(record->hash, &path_index, sizeof path_index);
    record->hash = hash_bytes(record->hash, &length, sizeof length);
    record->hash = hash_bytes(record->hash, &truncated, sizeof truncated);
    record->hash = hash_bytes(record->hash, data, length);
    record->values++;
}

/* One pass; `split_state` 0 feeds the input whole, otherwise it seeds the chunk lengths. */
static uint64_t run_pass(const uint8_t *data, size_t size, size_t scratch_capacity,
                         uint64_t split_state)
{
    char *scratch = malloc(scratch_capacity);
    pass_record_t record = {14695981039346656037u, 0, scratch, scratch_capacity};
    json_stream_t *stream = json_stream_open(QUERY_PATHS, QUERY_PATH_COUNT, scratch,
                                             scratch_capacity, record_value, &record);
    if (!scratch || !stream) {
        abort();
    }
    size_t offset = 0;
    bool fed = true;
    while (offset < size && fed) {
        size_t chunk_length = size - offset;
        if (split_state) {
            split_state = split_state * 6364136223846793005u + 1442695040888963407u;
            size_t wanted = 1 + (size_t) (split_state >> 33) % 64;
            chunk_length = wanted < chunk_length ? wanted : chunk_length;
        }
        uint8_t *chunk = malloc(chunk_length);
        if (!chunk) {
            abort();
        }
        memcpy(chunk, data + offset, chunk_length);
        fed = json_stream_feed(stream, chunk, chunk_length);
        free(chunk);
        offset += chunk_length;
    }
    bool whole = json_stream_end(stream);
    bool error = json_stream_error(stream);
    json_stream_close(stream);
    free(scratch);
    record.hash = hash_bytes(record.hash, &record.values, sizeof record.values);
    record.hash = hash_bytes(record.hash, &whole, sizeof whole);
    return hash_bytes(record.hash, &error, sizeof error);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's entry point
{
    uint64_t input_hash = hash_bytes(14695981039346656037u, data, size);
    size_t scratch_capacity = 1 + (size_t) (input_hash % 40);
    uint64_t whole = run_pass(data, size, scratch_capacity, 0);
    uint64_t split = run_pass(data, size, scratch_capacity, input_hash | 1);
    if (whole != split) {
        abort();
    }
    return 0;
}
