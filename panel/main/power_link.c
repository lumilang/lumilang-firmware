/* @req PWR-2 */
#include "power_link.h"

#include <string.h>

uint32_t power_frame_hash(const uint8_t *bytes, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++) hash = (hash ^ bytes[index]) * 16777619u;
    return hash;
}

bool power_wifi_hint(const power_record_t *record, uint8_t access_point[6], uint8_t *channel)
{
    if (record->wifi_channel == 0) return false;
    memcpy(access_point, record->wifi_access_point, 6);
    *channel = record->wifi_channel;
    return true;
}

void power_wifi_remember(power_record_t *record, const uint8_t access_point[6], uint8_t channel)
{
    memcpy(record->wifi_access_point, access_point, 6);
    record->wifi_channel = channel;
    power_record_seal(record);
}

void power_wifi_forget(power_record_t *record)
{
    memset(record->wifi_access_point, 0, 6);
    record->wifi_channel = 0;
    power_record_seal(record);
}

void power_link_note(power_link_t *link, power_link_event_t event, uint32_t now_ms)
{
    if (event == POWER_LINK_UP) {
        link->up = true;
        link->subscribed = false;
    } else if (event == POWER_LINK_SUBSCRIBED) {
        link->subscribed = true;
    }
    link->last_message_ms = now_ms;
}

bool power_link_settled(const power_link_t *link, uint32_t now_ms)
{
    return link->up && link->subscribed && now_ms - link->last_message_ms >= POWER_LINK_QUIET_MS;
}
