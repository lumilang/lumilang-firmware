#pragma once
/* @req SEC-10
 * Capability `ident`: a P-256 key made on this panel, kept in NVS namespace `ident` and never returned. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    CAP_IDENT_NONE = 0,   /* no key; a panel without valid time stays here */
    CAP_IDENT_KEY_MADE,
    CAP_IDENT_CLAIMED,    /* a request left this boot; RAM only */
    CAP_IDENT_CERTIFIED,  /* an issued certificate for our key is stored */
} cap_ident_state_t;

#define CAP_IDENT_CERT_MAX 768   /* DER; a one-link leaf is 0.45-0.6 KB */
#define CAP_IDENT_CSR_MAX  256   /* DER; about 190 */

cap_ident_state_t cap_ident_state(void);

/* "none", "key-made", "claimed", "certified": what up/health carries. */
const char *cap_ident_state_name(void);

/* Make the key unless there is one. ESP_ERR_INVALID_STATE without valid time (as do csr, cert_set, tls_acquire). */
esp_err_t cap_ident_make(void);

/* A PKCS#10 request for our key with an empty subject, signed by it; makes the key first; KEY_MADE becomes CLAIMED. */
esp_err_t cap_ident_csr(uint8_t *out, size_t cap, size_t *len);

/* Store an issued certificate (DER); refused unless it carries our public key. The chain is the handshake's to judge. */
esp_err_t cap_ident_cert_set(const uint8_t *der, size_t len);

/* Erase the key, the certificate and the whole namespace: a new key is a new identity. Needs no time. */
esp_err_t cap_ident_reset(void);

/* The transport hook, the only way key bytes leave: `use` gets cert and key (DER, valid until release); key is NULL
 * when the backend keeps it out of RAM. One holder at a time; CERTIFIED only. */
typedef void (*cap_ident_tls_use_t)(void *ctx, const uint8_t *cert, size_t cert_len,
                                    const uint8_t *key, size_t key_len);
esp_err_t cap_ident_tls_acquire(cap_ident_tls_use_t use, void *ctx);
void cap_ident_tls_release(void);
