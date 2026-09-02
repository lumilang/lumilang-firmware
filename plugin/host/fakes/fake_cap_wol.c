/* @req PLG-21
 * A fake of the `wol` capability. Exactly cap_wol's exposes list.
 *
 * Nothing is broadcast. A magic packet is fire-and-forget by definition, so
 * there is no reply to script: what a test can ask is whether one left, for
 * which MAC, and with which unicast copy. The default is to refuse, in the
 * only way this capability can - by reporting that nothing was sent - so a
 * plugin that shows "on" because the send succeeded is not accidentally
 * handed a success it never earned.
 *
 * @mirrors plugin/caps/cap_wol/cap_wol.c
 *   refuse  the IP stack is not up   -> whatever cap_tcp_up() said, passed
 *                                       through unchanged, which is what the
 *                                       default ESP_ERR_INVALID_STATE stands
 *                                       for until a test says otherwise
 *   fail    neither copy left        -> ESP_FAIL
 *   ok      at least one copy left   -> ESP_OK
 *   accept  a NULL last_ip           -> still sends; the broadcast copy is
 *                                       the one that matters on a segment
 *
 * Where it differs, and why that is safe: the real capability returns before
 * it builds a packet when the stack is down, while this one records the
 * attempt and then reports the refusal. Nothing on the wire distinguishes
 * them - there is no reply to a magic packet - and recording the attempt is
 * what lets a test assert that the plugin tried and was refused, which is the
 * branch a "could not wake it" message hangs off. The two copies are not
 * modelled at all: which of them reached the NIC is a property of the link,
 * not of the plugin, and the emulator is where that is checked.
 */
#include "cap_wol.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

static esp_err_t s_up = ESP_ERR_INVALID_STATE;
static int       s_sends;
static uint8_t   s_last_mac[6];
static char      s_last_ip[64];

void fake_wol_reset(void)
{
    s_up = ESP_ERR_INVALID_STATE;
    s_sends = 0;
    memset(s_last_mac, 0, sizeof(s_last_mac));
    s_last_ip[0] = '\0';
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_wol_wake(const uint8_t mac[6], const char *last_ip)
{
    s_sends++;
    if (mac) memcpy(s_last_mac, mac, sizeof(s_last_mac));
    snprintf(s_last_ip, sizeof(s_last_ip), "%s", last_ip ? last_ip : "");
    return s_up;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_wol_set_up(esp_err_t err) { s_up = err; }
int  fake_wol_send_count(void)      { return s_sends; }

const char *fake_wol_last_ip(void)
{
    return s_last_ip[0] ? s_last_ip : NULL;
}

/* The MAC of the most recent packet, as the usual colon-separated text, so a
 * test asserts on something it can read in a diff. NULL before the first. */
const char *fake_wol_last_mac(void)
{
    static char text[18];
    if (s_sends == 0) return NULL;
    snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x",
             s_last_mac[0], s_last_mac[1], s_last_mac[2],
             s_last_mac[3], s_last_mac[4], s_last_mac[5]);
    return text;
}
