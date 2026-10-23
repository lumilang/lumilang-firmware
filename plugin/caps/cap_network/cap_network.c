/* The `network` capability over esp_netif. @req NET-6 */
#include "cap_network.h"

#include <stdio.h>

#include "esp_netif.h"

/* Runs in the TCP/IP task (esp_netif_find_if), so the interface cannot be destroyed while it is read. */
static bool read_default(esp_netif_t *interface, void *context)
{
    esp_netif_ip_info_t ip = {0};
    if (interface != esp_netif_get_default_netif() || esp_netif_get_ip_info(interface, &ip) != ESP_OK || !ip.ip.addr) {
        return false;
    }
    cap_network_self_t *out = context;
    const char *description = esp_netif_get_desc(interface);
    esp_ip4addr_ntoa(&ip.ip, out->address, sizeof out->address);
    esp_ip4addr_ntoa(&ip.netmask, out->mask, sizeof out->mask);
    esp_ip4addr_ntoa(&ip.gw, out->gateway, sizeof out->gateway);
    snprintf(out->interface, sizeof out->interface, "%s", description ? description : "?");
    return true;
}

esp_err_t cap_network_self(cap_network_self_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (cap_network_self_t) {0};
    if (!esp_netif_get_default_netif()) {   /* no interface yet, or no stack: find_if needs a running TCP/IP task */
        return ESP_ERR_INVALID_STATE;
    }
    return esp_netif_find_if(read_default, out) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
