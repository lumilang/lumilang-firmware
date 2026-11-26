#pragma once
/*
 * Capability `ssdp` — find things on this network segment.
 *
 * One function. A plugin says what search target it wants and gets called back
 * with each responder's LOCATION; it does not get a socket, a multicast group,
 * or the raw response. Everything a Sonos or a DLNA renderer plugin actually
 * needs from SSDP is "what is out there and where is its description", and
 * that is the whole interface.
 */
#include <stdbool.h>

#include "esp_err.h"

/* Distinct responders one search dedupes (512 B of its stack); past them a responder may be reported twice. */
#define CAP_SSDP_MAX_SOURCES 32

/* Called once per responder. Returning false stops the search early. */
typedef bool (*cap_ssdp_hit_t)(const char *location, const char *usn,
                               void *user);

/* Multicast an M-SEARCH for `st` and collect answers until `timeout_ms`. */
esp_err_t cap_ssdp_search(const char *st, int timeout_ms, cap_ssdp_hit_t cb,
                          void *user);
