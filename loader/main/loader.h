/* @req OTA-11 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "chainload.h"
#include "esp_err.h"
#include "esp_partition.h"

/* The network: Wi-Fi from NVS `wifi`, or openeth under QEMU. Blocks until an address or the timeout. */
bool network_up(int timeout_seconds);

/* The broker, from NVS `kp.mqtt-link`; reports on up/ota, takes CHAIN on dn/ctrl. */
void link_start(void);
bool link_ready(int timeout_seconds);
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Blocks for a new order from the broker; true when one was stored. */
bool link_wait_order(int timeout_seconds);
#if CHAIN_HAS_TOPIC
bool link_fetch_topic(const chain_order_t *order, chain_sink_t *sink, char *why, size_t why_size);
#endif
