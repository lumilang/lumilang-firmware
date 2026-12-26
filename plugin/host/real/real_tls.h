#pragma once
/* The live panel's TLS: mbedTLS of the IDF tree over a non-blocking socket, driven by mqtt-link's own esp-tls hook. */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef struct real_tls real_tls_t;

/* NULL without memory. `name` is what esp-tls hands mbedTLS: the common name asked for, else the address's host. */
real_tls_t *real_tls_open(int socket_id, const char *name, esp_err_t (*attach)(void *conf));
/* 1 once the handshake is done, 0 while it waits for the socket, negative with mbedTLS's error. */
int real_tls_step(real_tls_t *tls);
/* As recv() and send(): bytes moved, -1 with errno EAGAIN for not yet, 0 for the end. */
long real_tls_read(real_tls_t *tls, void *bytes, size_t length);
long real_tls_write(real_tls_t *tls, const void *bytes, size_t length);
void real_tls_close(real_tls_t *tls);
