#pragma once
/*
 * Capability `tls` — an authenticated TLS stream.
 *
 * Four functions. Note what is absent: there is no way for a plugin to supply
 * its own trust store, skip verification, or reach the underlying mbedTLS
 * context. Those are exactly the knobs that turn a downloadable plugin into a
 * downgrade attack, and leaving them out of the header is cheaper than
 * auditing every plugin that might have found them.
 */
#include <stddef.h>

#include "esp_err.h"

typedef struct cap_tls_conn cap_tls_conn_t;

/* Connect and complete the handshake, verifying the peer against the
 * certificate bundle compiled into the image. NULL on failure. */
cap_tls_conn_t *cap_tls_connect(const char *host, int port, int timeout_ms);

int cap_tls_write(cap_tls_conn_t *c, const void *buf, size_t len);
int cap_tls_read(cap_tls_conn_t *c, void *buf, size_t len);
void cap_tls_close(cap_tls_conn_t *c);
