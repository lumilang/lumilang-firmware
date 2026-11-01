/* See panel_mqtt_core.h. */
#include "panel_mqtt_core.h"

#if defined(PANEL_MQTT_OTA) || defined(PANEL_MQTT_PLUG)

#include <string.h>

#include "panel_ota_mqtt.h"

int mqtt_core_route(const char *base, size_t base_length, const char *const *names, int count, const char *topic,
                    int topic_length)
{
    if (!topic || topic_length <= (int) base_length || memcmp(topic, base, base_length)) {
        return -1;
    }
    const char *verb = topic + base_length;
    int length = topic_length - (int) base_length;
    for (int index = 0; index < count; index++) {
        if ((int) strlen(names[index]) == length && !memcmp(names[index], verb, (size_t) length)) {
            return index + 1;
        }
    }
    return 0;
}

mqtt_core_chunk_status_t mqtt_core_chunk(mqtt_core_chunk_t *chunk, const char **data, int *length, int offset, int total,
                                         uint32_t expected, mqtt_core_say_t say)
{
    if (total < 4) {
        say("refused: a data message of %d bytes carries no offset", total);
        return MQTT_CORE_CHUNK_REFUSED;
    }
    if (offset == 0) {
        mqtt_core_chunk_reset(chunk);
    }
    uint32_t at;
    if (!panel_ota_mqtt_read_prefix(chunk->prefix, &chunk->prefix_length, data, length, &at)) {
        return MQTT_CORE_CHUNK_WAIT;
    }
    if (chunk->placed) {
        return MQTT_CORE_CHUNK_NEXT;
    }
    if (at != expected) {
        say("refused: chunk declares offset %u, expected %u", (unsigned) at, (unsigned) expected);
        return MQTT_CORE_CHUNK_REFUSED;
    }
    chunk->placed = true;
    return MQTT_CORE_CHUNK_FIRST;
}

#endif
