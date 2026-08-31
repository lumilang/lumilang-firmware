#pragma once
/*
 * Capability `upnp.av`, published by the upnp-av plugin.
 *
 * A library here is a plugin like any other: it has a manifest, a directory
 * and the same four entry points, and it happens to publish a capability
 * instead of a screen. Consumers ask for `upnp.av ^1.2` exactly the way they
 * ask for `ssdp ^1.0`, so there is one integration mechanism rather than a
 * core one and a plugin-to-plugin one. A second path is how this rots.
 */
#include <stdbool.h>

#include "esp_err.h"

typedef struct {
    char location[192];     /* device description URL from SSDP */
    char control[192];      /* AVTransport control URL, absolute */
    char name[64];          /* friendlyName, for the panel to show */
    bool found;
} upnp_av_device_t;

/* Discover the first AV renderer on the segment. */
esp_err_t upnp_av_discover(upnp_av_device_t *out, int timeout_ms);

/* Invoke one AVTransport or RenderingControl action. `args_xml` is the inner
 * body of the SOAP action element, which is where the per-action difference
 * between Play, Pause and SetVolume lives. */
esp_err_t upnp_av_action(const upnp_av_device_t *dev, const char *service,
                         const char *action, const char *args_xml);

/* The address of this library's single shared state.
 *
 * Purely observability, and it is here because the sharing claim is worth
 * being able to check rather than assert: two plugins in one image print this
 * and the values are identical, because the linker gave them one copy. */
const void *upnp_av_shared(void);
