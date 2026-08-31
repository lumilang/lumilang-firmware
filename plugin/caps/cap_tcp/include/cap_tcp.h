#pragma once
/*
 * Capability `tcp` — IP connectivity and outbound stream sockets.
 *
 * Three functions, and that is the whole published surface. It is deliberately
 * not "lwip, reachable from a plugin": a capability that re-exports somebody
 * else's whole API is not a boundary, it is a hole with a name on it. A plugin
 * that needs setsockopt has to argue for widening this header, in a diff.
 */
#include <stdbool.h>

#include "esp_err.h"

/* Bring the stack up. Idempotent; every capability that needs a socket calls
 * it rather than assuming the application did. */
esp_err_t cap_tcp_up(void);

/* Connect to host:port. Returns a socket descriptor or -1. */
int cap_tcp_connect(const char *host, int port, int timeout_ms);

void cap_tcp_close(int fd);
