#pragma once
/*
 * Capability `wol` — switch a sleeping device on.
 *
 * One function, and a different shape from every other capability here: it
 * does not connect to a host, it shouts at the segment. A Wake-on-LAN magic
 * packet is a UDP broadcast, because the device it is for has no IP stack
 * awake to be addressed - only a NIC listening for its own MAC repeated
 * sixteen times. That is why this is its own capability rather than a function
 * on `tcp`: a plugin that declares `wol` is declaring "I broadcast", and a
 * reader of its manifest can see that without opening the code.
 *
 * Fire-and-forget by nature. A return of ESP_OK means a packet left this
 * board; it says nothing about whether anything heard it, and a caller that
 * shows "on" because the send succeeded is lying to the person in front of
 * the panel. Confirm by asking the device, once it can answer.
 */
#include <stdint.h>

#include "esp_err.h"

/* Send the magic packet for `mac`: broadcast to the local segment, plus a
 * unicast copy to `last_ip` when it is non-NULL (the address the device had
 * before it went to sleep - a switch that still holds its port mapping
 * delivers that copy where a broadcast might be filtered). Each destination
 * gets several back-to-back sends, not one, because nothing acks a magic
 * packet and a single UDP datagram is routinely dropped.
 * ESP_OK if at least one copy was sent. */
esp_err_t cap_wol_wake(const uint8_t mac[6], const char *last_ip);
