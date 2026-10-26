/* The relay's write-forward, read-cache and notify-poll, platform-free: every radio call is PLG-110's own, over
 * the one connection cap_ble_mitm_connect (PLG-114) already granted. @req PLG-111 @req PLG-112 */
#include "cap_ble_mitm_relay.h"

#include <string.h>

int32_t cap_ble_mitm_relay_start(int32_t connection, const cap_ble_mitm_mirror_t *plan, cap_ble_mitm_relay_t *out)
{
    if (!plan || !out || !plan->characteristic_count || plan->characteristic_count > CAP_BLE_MITM_CHARACTERISTICS_MAX)
        return CAP_BLE_ERR_ARGUMENT;
    *out = (cap_ble_mitm_relay_t) {.connection = connection, .characteristic_count = plan->characteristic_count};
    for (size_t index = 0; index < plan->characteristic_count; index++)
        out->real_value_handle[index] = plan->characteristics[index].real_value_handle;
    return 0;
}

static bool valid_index(const cap_ble_mitm_relay_t *relay, uint8_t mirror_index)
{
    return relay && mirror_index < relay->characteristic_count;
}

int32_t cap_ble_mitm_relay_write(cap_ble_mitm_relay_t *relay, uint8_t mirror_index, const uint8_t *data,
                                 size_t length, bool response, const char *owner)
{
    if (!valid_index(relay, mirror_index) || !data) return CAP_BLE_ERR_ARGUMENT;
    int32_t result = cap_ble_value_write(relay->connection, relay->real_value_handle[mirror_index], data, length,
                                         response, owner);
    if (result > 0) {   /* cache only once the real device accepted it - a refused write never faked as cached */
        size_t cached = length < CAP_BLE_VALUE_MAX ? length : CAP_BLE_VALUE_MAX;
        memcpy(relay->cache[mirror_index], data, cached);
        relay->cache_length[mirror_index] = (uint8_t) cached;
    }
    return result;
}

int32_t cap_ble_mitm_relay_cached_value(const cap_ble_mitm_relay_t *relay, uint8_t mirror_index, uint8_t *out,
                                        size_t room)
{
    if (!valid_index(relay, mirror_index) || !out) return CAP_BLE_ERR_ARGUMENT;
    size_t length = relay->cache_length[mirror_index];
    if (length > room) return CAP_BLE_ERR_SIZE;
    memcpy(out, relay->cache[mirror_index], length);
    return (int32_t) length;
}

int32_t cap_ble_mitm_relay_poll(cap_ble_mitm_relay_t *relay, uint8_t *mirror_indices_out, size_t room)   // namecheck: ok plural of index, missing from the wordlist
{
    if (!relay || !mirror_indices_out) return CAP_BLE_ERR_ARGUMENT;
    cap_ble_notification_t notifications[CAP_BLE_NOTIFICATIONS_MAX];
    uint32_t next, skipped;
    int32_t count = cap_ble_notifications_read(relay->connection, relay->notifications_cursor, notifications,
                                               CAP_BLE_NOTIFICATIONS_MAX, &next, &skipped);
    if (count < 0) return count;
    relay->notifications_cursor = next;
    size_t written = 0;
    for (int32_t index = 0; index < count; index++) {
        for (size_t mirror_index = 0; mirror_index < relay->characteristic_count; mirror_index++) {
            if (relay->real_value_handle[mirror_index] != notifications[index].handle) continue;
            size_t length =
                notifications[index].length < CAP_BLE_VALUE_MAX ? notifications[index].length : CAP_BLE_VALUE_MAX;
            memcpy(relay->cache[mirror_index], notifications[index].value, length);
            relay->cache_length[mirror_index] = (uint8_t) length;
            if (written < room) mirror_indices_out[written++] = (uint8_t) mirror_index;
            break;
        }
    }
    return (int32_t) written;
}
