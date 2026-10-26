/* The MITM relay's only call into cap_ble.c: PLG-110's grant lookup, then its own connect, so an address outside
 * the grant is refused before any radio call and there is no second path that skips the check. @req PLG-114 */
#include "cap_ble_mitm.h"

#include "cap_ble.h"

int32_t cap_ble_mitm_connect(const char *plugin_id, const uint8_t *address, uint32_t timeout_ms)
{
    cap_ble_grant_t grant;
    int32_t refused = cap_ble_grant_for(plugin_id, &grant);
    return refused ? refused : cap_ble_connect(&grant, address, timeout_ms);
}
