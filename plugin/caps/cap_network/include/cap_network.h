#pragma once
/* Capability `network`: the panel's own link as its stack holds it; it brings nothing up and sends nothing. @req NET-6 */
#include "esp_err.h"

#define CAP_NETWORK_ADDRESS_MAX   16   /* "255.255.255.255" and its NUL */
#define CAP_NETWORK_INTERFACE_MAX 16

/* Dotted quads. */
typedef struct {
    char address[CAP_NETWORK_ADDRESS_MAX];
    char mask[CAP_NETWORK_ADDRESS_MAX];
    char gateway[CAP_NETWORK_ADDRESS_MAX];       /* "0.0.0.0" on a link with no gateway */
    char interface[CAP_NETWORK_INTERFACE_MAX];   /* esp_netif's description: "sta", "ap", "eth" */
} cap_network_self_t;

/* The default interface's, read on every call. ESP_ERR_INVALID_STATE (out zeroed) while it holds no address. */
esp_err_t cap_network_self(cap_network_self_t *out);
