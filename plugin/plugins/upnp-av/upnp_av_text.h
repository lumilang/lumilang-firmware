#pragma once
/*
 * The half of upnp-av that is only text.
 *
 * Everything here is a pure function of a string: no socket, no allocator,
 * no ESP-IDF. That is not tidiness, it is what makes PLG-20 possible for the
 * plugins built on this library - a fault envelope, a double-escaped DIDL and
 * a relative controlURL can all be asserted on a host in milliseconds, against
 * the captured bytes, with no board and no emulator in the way.
 *
 * This header is component-private on purpose: it sits next to the source
 * rather than in include/, so a consumer that reaches for it has to reach past
 * the manifest to do it. `upnp_av_tag` and `upnp_av_unescape` are declared in
 * the public header as well, because they are part of the published
 * capability; the `uav_` names below are not, and nothing outside this
 * component may call them.
 */
#include <stdbool.h>
#include <stddef.h>

/* scheme://host[:port] of `url`, without the path. */
void uav_base_of(const char *url, char *out, size_t cap);

/* Resolve a controlURL, which descriptions give relative to the device root. */
void uav_absolute(const char *base, const char *rel, char *out, size_t cap);

/* True if `reply` is a SOAP fault. `code` gets the UPnP errorCode, or 0 when
 * the fault carries none. */
bool uav_fault_code(const char *reply, int *code);

/* Both of these are the public capability surface; they live here because
 * they are text and the tests need them without an IDF. */
bool upnp_av_tag(const char *xml, const char *tag, char *out, size_t cap);
void upnp_av_unescape(char *s);
