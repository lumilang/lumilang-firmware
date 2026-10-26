#pragma once
/* The MITM relay's one path to a real peripheral (display-fleet#3255): PLG-110's own compiled grant and connect, so
 * a relay session can target no address its grant does not name (PLG-114). This only gates the central-side link;
 * the dual-role relay core that would call it (PLG-111) does not exist yet. @req PLG-114 */
#include <stdint.h>

/* Connects as the central role to `plugin_id`'s one compiled peripheral grant (`hardware.ble`, PLG-110): the
 * connection id (> 0), or whatever cap_ble_connect answers, including NOT_GRANTED when `plugin_id` has no grant or
 * `address` is outside it. `address` NULL resolves the grant's own target, as cap_ble_connect does. */
int32_t cap_ble_mitm_connect(const char *plugin_id, const uint8_t *address, uint32_t timeout_ms);

/* Like cap_ble_mitm_connect, but pairs before discovery begins (cap_ble_connect_paired) instead of after it
 * succeeds - for a peripheral that refuses discovery itself without pairing first; the relay's own choice of
 * when to use this over cap_ble_mitm_connect is not made here. Same answers, same grant (PLG-114, PLG-112). */
int32_t cap_ble_mitm_connect_paired(const char *plugin_id, const uint8_t *address, uint32_t timeout_ms);

/* Pairs the central-side link `connection` (from cap_ble_mitm_connect) as `plugin_id`, with no input or output
 * capability (Just Works only): 0 begun, or whatever cap_ble_security_start answers. The result lands in
 * cap_ble_link_status()'s `encrypted`/`security_error`. This is a separate bond from whatever the phone pairs
 * with the panel's own peripheral role (cap_ble_mitm_mirror_nimble.c): no key material crosses between them
 * (PLG-112). */
int32_t cap_ble_mitm_pair(const char *plugin_id, int32_t connection);
