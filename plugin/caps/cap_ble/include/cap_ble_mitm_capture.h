#pragma once
/* Every relayed GATT operation, both directions, timestamped and bounded (PLG-113): a full ring overwrites its
 * oldest frame and counts it in `dropped`, never silently - this project's own rule against a silent cap.
 * Platform-free; the caller (cap_ble_mitm_mirror_nimble.c, the relay's own write/poll call sites) appends.
 * Export (an MQTT control-channel verb, mirroring BLESCAN/BLECONN's shape) is a later increment; this is the
 * buffer alone. @req PLG-113 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_ble.h"

#define CAP_BLE_MITM_CAPTURE_MAX 32u   /* frames kept; more overwrite the oldest, counted in `dropped` */

typedef enum {
    CAP_BLE_MITM_CAPTURE_PHONE_WRITE = 1,     /* the phone wrote a mirrored characteristic */
    CAP_BLE_MITM_CAPTURE_PHONE_READ,          /* the phone read one; the cache answered */
    CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY,   /* the real peripheral notified or indicated */
} cap_ble_mitm_capture_direction_t;

typedef struct {
    uint32_t sequence;
    cap_ble_mitm_capture_direction_t direction;
    uint8_t mirror_index;
    uint32_t at_ms;
    uint16_t length;      /* the value's whole length, even past CAP_BLE_VALUE_MAX */
    bool truncated;
    uint8_t value[CAP_BLE_VALUE_MAX];
} cap_ble_mitm_capture_frame_t;

typedef struct {
    cap_ble_mitm_capture_frame_t frames[CAP_BLE_MITM_CAPTURE_MAX];
    size_t head;         /* the ring's next write position */
    uint32_t sequence;    /* the next frame's own sequence number */
    uint32_t dropped;     /* frames overwritten before anyone read them */
} cap_ble_mitm_capture_t;

/* Clears `capture`: an empty ring, sequence restarting at 1, nothing dropped yet. */
void cap_ble_mitm_capture_reset(cap_ble_mitm_capture_t *capture);

/* Appends one frame; `now_ms` is the caller's own clock. Always succeeds - a capture frame is never refused, a
 * full ring overwrites its oldest and counts it in `dropped` instead. A `length` past CAP_BLE_VALUE_MAX keeps
 * only the first CAP_BLE_VALUE_MAX bytes and sets `truncated`, as cap_ble.c's own notification ring does. */
void cap_ble_mitm_capture_append(cap_ble_mitm_capture_t *capture, cap_ble_mitm_capture_direction_t direction,
                                 uint8_t mirror_index, uint32_t now_ms, const uint8_t *value, size_t length);

/* Frames with sequence > `since` (0 for all kept), oldest first, at most `room`; their count. `*next` is the
 * cursor to pass next time: the last one written, or the head when none were. */
size_t cap_ble_mitm_capture_read(const cap_ble_mitm_capture_t *capture, uint32_t since,
                                 cap_ble_mitm_capture_frame_t *out, size_t room, uint32_t *next);

/* "phone-write", "phone-read", "peripheral-notify"; "" for an unknown value. */
const char *cap_ble_mitm_capture_direction_name(cap_ble_mitm_capture_direction_t direction);
