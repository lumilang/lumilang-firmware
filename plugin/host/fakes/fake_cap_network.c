/* @req PLG-21
 * A fake of the `network` capability. Exactly cap_network's exposes list; no address until a test gives it one.
 *
 * @mirrors plugin/caps/cap_network/cap_network.c
 *   refuse  NULL out                        -> ESP_ERR_INVALID_ARG
 *   refuse  no address on the default link  -> ESP_ERR_INVALID_STATE, out zeroed
 *   ok      an address                      -> ESP_OK, dotted quads and the interface's description
 */
#include "cap_network.h"

#include <stdio.h>

#include "fakes.h"

static cap_network_self_t s_self;
static bool s_linked;

void fake_network_reset(void)
{
    s_self = (cap_network_self_t) {0};
    s_linked = false;
}

void fake_network_self(const char *address, const char *mask, const char *gateway, const char *interface)
{
    snprintf(s_self.address, sizeof s_self.address, "%s", address);
    snprintf(s_self.mask, sizeof s_self.mask, "%s", mask);
    snprintf(s_self.gateway, sizeof s_self.gateway, "%s", gateway);
    snprintf(s_self.interface, sizeof s_self.interface, "%s", interface);
    s_linked = true;
}

esp_err_t cap_network_self(cap_network_self_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    *out = s_linked ? s_self : (cap_network_self_t) {0};
    return s_linked ? ESP_OK : ESP_ERR_INVALID_STATE;
}
