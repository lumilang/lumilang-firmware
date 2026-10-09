#pragma once
/* @req SEC-10
 * Where the key lives. The device's is NVS and PSA (ident_backend_esp.c); a host test supplies its own. */
#include "esp_err.h"

#include <stddef.h>
#include <stdint.h>

esp_err_t ident_be_make(uint8_t pub[65]);                    /* new key, persisted, replacing any */
esp_err_t ident_be_pub(uint8_t *pub);                        /* ESP_ERR_NOT_FOUND: no key; NULL pub: only ask */
esp_err_t ident_be_sign(const uint8_t *msg, size_t n, uint8_t sig[64]);   /* ECDSA P-256 over SHA-256(msg), r||s */
esp_err_t ident_be_key_der(uint8_t *out, size_t *len);       /* SEC1 DER for TLS; ESP_ERR_NOT_SUPPORTED if never in RAM */
esp_err_t ident_be_put(const char *name, const uint8_t *der, size_t len);   /* "cert", "self" or "taken" */
esp_err_t ident_be_get(const char *name, uint8_t *out, size_t *len);  /* ESP_ERR_NOT_FOUND: none; NULL out: length */
esp_err_t ident_be_sha256(const uint8_t *msg, size_t n, uint8_t out[32]);
esp_err_t ident_be_wipe(void);                               /* key, certificates, the whole namespace */
