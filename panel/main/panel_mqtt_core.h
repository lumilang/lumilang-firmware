/* What the firmware receiver (panel_ota_mqtt.c) and the plugin receiver (panel_plug_mqtt.c) do the same way: name the verb
 * under their topic, and place one data chunk by its four-byte offset. Only a build with a receiver compiles it
 * (PANEL_MQTT_OTA or PANEL_MQTT_PLUG). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*mqtt_core_say_t)(const char *format, ...);

/* The chunk now arriving: its offset prefix, assembled across fragments because nothing guarantees the first fragment is
 * four bytes long, and whether that offset has been checked yet. */
typedef struct {
    uint8_t prefix[4];
    int prefix_length;
    bool placed;
} mqtt_core_chunk_t;

typedef enum {
    MQTT_CORE_CHUNK_WAIT,      /* still assembling the prefix: more of this message to come */
    MQTT_CORE_CHUNK_REFUSED,   /* said why; the caller drops the transfer */
    MQTT_CORE_CHUNK_FIRST,     /* the offset was just checked against `expected`: `*data`/`*length` are the body */
    MQTT_CORE_CHUNK_NEXT       /* a later fragment of a placed chunk: `*data`/`*length` are the body */
} mqtt_core_chunk_status_t;

static inline void mqtt_core_chunk_reset(mqtt_core_chunk_t *chunk)
{
    chunk->prefix_length = 0;
    chunk->placed = false;
}

/* Where a topic goes: -1 when it is not under `base` (not ours), else the 1-based index among `names` of the verb that
 * follows `base`, 0 when it is none of them. */
int mqtt_core_route(const char *base, size_t base_length, const char *const *names, int count, const char *topic,
                    int topic_length);

/* One fragment of a data message of `total` bytes starting at `offset`: its prefix, the check that a chunk begins at
 * `expected`, and the body that is left. */
mqtt_core_chunk_status_t mqtt_core_chunk(mqtt_core_chunk_t *chunk, const char **data, int *length, int offset, int total,
                                         uint32_t expected, mqtt_core_say_t say);
