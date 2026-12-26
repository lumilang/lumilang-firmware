#pragma once
/* @req SEC-37 @req SEC-40. How a wss:// server's certificate is checked: `name:<host>` against the public authorities,
 * `pin:<SHA-256 of the certificate>` against that one certificate, "" by the address's own host name. */
#include <stdbool.h>

#include "mqtt_client.h"

#ifndef MQTT_LINK_MFL
#define MQTT_LINK_MFL MBEDTLS_SSL_MAX_FRAG_LEN_4096
#endif
#define TLS_STACK 12288   /* a client task that runs a handshake; unmeasured on this task. @req DEV-54 */

/* A guest's client: any certificate, since the pairing itself proves the server. */
void tls_guest(esp_mqtt_client_config_t *config);

/* The panel's own client, `check` kept with its login and outliving `config`; false for a check it cannot read. */
bool tls_server(esp_mqtt_client_config_t *config, const char *check);

/* The server last dialed as the panel itself served another certificate than the pinned one. */
bool tls_changed(void);

/* The handshake's records fit this board's RAM; `settings` is esp-tls's mbedtls_ssl_config. */
bool tls_records_fit(void *settings);
