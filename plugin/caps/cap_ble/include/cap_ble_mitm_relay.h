#pragma once
/* The relay's data path, platform-free: forwards the phone's writes to the real peripheral over PLG-110's own
 * cap_ble_value_write, and feeds the real peripheral's notifications into a cache a NimBLE access_cb (target
 * only) serves and announces. Nothing here reaches the radio except through the connection cap_ble_mitm_connect
 * (PLG-114) already granted - no second path. A write the real device refuses (PAIRING, ENCRYPTION, or any other
 * named code) is answered as itself, never masked as success. @req PLG-111 @req PLG-112 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_ble.h"
#include "cap_ble_mitm_capture.h"
#include "cap_ble_mitm_mirror.h"

typedef struct {
    int32_t connection;
    uint16_t real_value_handle[CAP_BLE_MITM_CHARACTERISTICS_MAX];
    uint8_t cache[CAP_BLE_MITM_CHARACTERISTICS_MAX][CAP_BLE_VALUE_MAX];
    uint8_t cache_length[CAP_BLE_MITM_CHARACTERISTICS_MAX];
    uint8_t characteristic_count;
    uint32_t notifications_cursor;
} cap_ble_mitm_relay_t;

/* Ties `plan` (cap_ble_mitm_plan_from_connection) to `connection`'s own real value handles, for forwarding; 0, or
 * CAP_BLE_ERR_ARGUMENT (no characteristics, or more than this relay holds). The cache starts empty: a read before
 * the first poll or write answers length 0, not a stale or fabricated value. */
int32_t cap_ble_mitm_relay_start(int32_t connection, const cap_ble_mitm_mirror_t *plan, cap_ble_mitm_relay_t *out);

/* The phone wrote `data` to the mirrored characteristic `mirror_index`: cached at once, then forwarded to the
 * real peripheral's own value handle over cap_ble_value_write (PLG-110); the operation id (> 0), or whatever
 * cap_ble_value_write answers, including a named refusal when the real device requires authentication or
 * encryption it does not have - never masked as success. CAP_BLE_ERR_ARGUMENT for an index past the relay's own
 * count or a NULL `data`. */
int32_t cap_ble_mitm_relay_write(cap_ble_mitm_relay_t *relay, uint8_t mirror_index, const uint8_t *data,
                                 size_t length, bool response, const char *owner);

/* The phone read the mirrored characteristic `mirror_index`: the cached value (the real device's last known one),
 * never the radio directly; its length, or ARGUMENT (a bad index or NULL `out`), SIZE (`room` too small). */
int32_t cap_ble_mitm_relay_cached_value(const cap_ble_mitm_relay_t *relay, uint8_t mirror_index, uint8_t *out,
                                        size_t room);

/* Reads the real connection's notifications since the relay's own cursor (cap_ble_notifications_read, PLG-110),
 * updates the cache of every one whose handle matches a mirrored characteristic, and writes each one's mirror
 * index to `mirror_indices_out` (at most `room`) so the caller can announce it to the phone (ble_gatts_chr_updated,
 * cap_ble_mitm_mirror_nimble.c); the count written, or CONNECTION, ARGUMENT. A notification from an unmatched
 * handle is already counted by cap_ble_notifications_read itself (notifications_unknown), not here. */
int32_t cap_ble_mitm_relay_poll(cap_ble_mitm_relay_t *relay, uint8_t *mirror_indices_out, size_t room);   // namecheck: ok plural of index, missing from the wordlist

/* NimBLE-only (cap_ble_mitm_mirror_nimble.c): attaches `relay` so the mirror's access callback serves its cache
 * and forwards its writes, and starts a fresh capture (below); NULL detaches it (reads answer empty, writes are
 * refused) without unregistering the table itself or clearing what was already captured. No host double: no
 * host test reaches either of the next two declarations. */
void cap_ble_mitm_mirror_attach_relay(cap_ble_mitm_relay_t *relay);

/* NimBLE-only: polls the attached relay for the real peripheral's notifications (cap_ble_mitm_relay_poll) and
 * announces each updated characteristic to a subscribed phone (ble_gatts_chr_updated); call periodically. A
 * no-op with no relay attached. */
void cap_ble_mitm_mirror_announce_updates(void);

/* NimBLE-only: the mirror's own capture ring (PLG-113), appended by the access callback and
 * cap_ble_mitm_mirror_announce_updates above; never NULL, reset each time a relay attaches. A future export
 * path (an MQTT control-channel verb) reads from this; none exists yet. */
const cap_ble_mitm_capture_t *cap_ble_mitm_mirror_capture(void);
