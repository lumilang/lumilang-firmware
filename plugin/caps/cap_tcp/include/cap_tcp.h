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

/* Is host:port accepting connections? Returns how long the handshake took, in
 * milliseconds, or -1.
 *
 * Not the same thing as connect-and-close, which is why it is here rather than
 * left to every caller. cap_tcp_connect() blocks in connect(2), and lwIP's
 * retry schedule for a host that is simply not there is measured in seconds -
 * so a caller sweeping sixty addresses with it spends a quarter of an hour and
 * has no way to shorten that from outside. This one is a non-blocking connect
 * with the wait in select(2), so the caller's timeout is the timeout, and a
 * filtered port costs exactly what it was told to cost.
 *
 * It exists as a capability rather than as socket code inside a plugin because
 * "connect with a timeout" already lives here, and a second implementation of
 * it is how the two drift. */
int cap_tcp_probe(const char *host, int port, int timeout_ms);

void cap_tcp_close(int fd);
