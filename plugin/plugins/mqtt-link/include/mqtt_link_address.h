#pragma once
/* A server's address as text (mqtt_link_address.c). @req PROV-2 @req UI-216 */
#include <stdbool.h>
#include <stddef.h>

#include "mqtt_link_keep.h"

/* Printable ASCII (0x21 to 0x7E) without the `refused` bytes. */
bool address_printable(const char *text, const char *refused);
/* Shorter than `room`, and no byte a URI, a topic or a JSON string would read as structure. */
bool address_plain(const char *text, size_t room);
/* `scheme://host:port` and `path`; false when it does not fit or the host or port is none. */
bool address_uri(char uri[MQTT_LINK_URI_MAX], const char *scheme, const char *host, unsigned long port, const char *path);
/* `host[:port]` at the start of `text`, `*port` left as it is without one; what follows, or NULL when it is neither. */
const char *address_take(const char *text, char host[MQTT_LINK_URI_MAX], unsigned long *port);
/* What follows the scheme a person typed, with its transport and port; `typed` itself, and both as they were, without one. */
const char *address_scheme(const char *typed, const char **scheme, unsigned long *port);
/* cap_mqtt_own_address() */
bool address_own(const char *typed, char uri[MQTT_LINK_URI_MAX]);
