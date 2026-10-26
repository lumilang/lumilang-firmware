/* The relay's capture ring, platform-free: a frame is never refused, a full ring overwrites its oldest and
 * counts it, never silently. @req PLG-113 */
#include "cap_ble_mitm_capture.h"

#include <string.h>

void cap_ble_mitm_capture_reset(cap_ble_mitm_capture_t *capture)
{
    if (capture) *capture = (cap_ble_mitm_capture_t) {0};
}

void cap_ble_mitm_capture_append(cap_ble_mitm_capture_t *capture, cap_ble_mitm_capture_direction_t direction,
                                 uint8_t mirror_index, uint32_t now_ms, const uint8_t *value, size_t length)
{
    if (!capture) return;
    bool overwrites = capture->sequence >= CAP_BLE_MITM_CAPTURE_MAX;
    size_t kept = length < CAP_BLE_VALUE_MAX ? length : CAP_BLE_VALUE_MAX;
    cap_ble_mitm_capture_frame_t *frame = &capture->frames[capture->head];
    *frame = (cap_ble_mitm_capture_frame_t) {
        .sequence = ++capture->sequence,
        .direction = direction,
        .mirror_index = mirror_index,
        .at_ms = now_ms,
        .length = (uint16_t) length,
        .truncated = length > CAP_BLE_VALUE_MAX,
    };
    if (value && kept) memcpy(frame->value, value, kept);
    capture->head = (capture->head + 1) % CAP_BLE_MITM_CAPTURE_MAX;
    if (overwrites) capture->dropped++;
}

size_t cap_ble_mitm_capture_read(const cap_ble_mitm_capture_t *capture, uint32_t since,
                                 cap_ble_mitm_capture_frame_t *out, size_t room, uint32_t *next)
{
    if (!capture || !out || !room) {
        if (next) *next = capture ? capture->sequence : 0;
        return 0;
    }
    uint32_t oldest_kept =
        capture->sequence > CAP_BLE_MITM_CAPTURE_MAX ? capture->sequence - CAP_BLE_MITM_CAPTURE_MAX : 0;
    uint32_t start = since > oldest_kept ? since : oldest_kept;
    size_t written = 0;
    for (uint32_t sequence = start + 1; sequence <= capture->sequence && written < room; sequence++)
        out[written++] = capture->frames[(sequence - 1) % CAP_BLE_MITM_CAPTURE_MAX];
    if (next) *next = written ? out[written - 1].sequence : capture->sequence;
    return written;
}

const char *cap_ble_mitm_capture_direction_name(cap_ble_mitm_capture_direction_t direction)
{
    switch (direction) {
    case CAP_BLE_MITM_CAPTURE_PHONE_WRITE: return "phone-write";
    case CAP_BLE_MITM_CAPTURE_PHONE_READ: return "phone-read";
    case CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY: return "peripheral-notify";
    default: return "";
    }
}
