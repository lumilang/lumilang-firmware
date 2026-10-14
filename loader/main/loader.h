/* @req OTA-11 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "chainload.h"
#include "esp_err.h"
#include "esp_partition.h"

/* The image sink: every byte to the app slot as it arrives, never buffered. */
bool sink_begin(const esp_partition_t *app, uint32_t size, char *why, size_t why_size);
bool sink_write(const void *data, size_t length, char *why, size_t why_size);
/* Verifies length, sha256, the image (and its signature in a signed build), project and version, then points otadata at the app. */
bool sink_end(const chain_order_t *order, char *why, size_t why_size);
void sink_abort(void);
uint32_t sink_written(void);

/* The network: Wi-Fi from NVS `wifi`, or openeth under QEMU. Blocks until an address or the timeout. */
bool network_up(int timeout_seconds);

/* The broker, from NVS `kp.mqtt-link`; reports on up/ota, takes CHAIN on dn/ctrl. */
void link_start(void);
bool link_ready(int timeout_seconds);
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Blocks for a new order from the broker; true when one was stored. */
bool link_wait_order(int timeout_seconds);
#if CHAIN_HAS_TOPIC
bool link_fetch_topic(const chain_order_t *order, char *why, size_t why_size);
#endif
