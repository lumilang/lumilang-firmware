#pragma once
/* @req SEC-10
 * Capability `ident`: a P-256 key made on this panel, kept in NVS namespace `ident` and never returned. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    CAP_IDENT_NONE = 0,   /* no key: no link yet */
    CAP_IDENT_KEY_MADE,
    CAP_IDENT_CLAIMED,    /* a request left this boot; RAM only */
    CAP_IDENT_CERTIFIED,  /* an issued certificate for our key is stored */
    CAP_IDENT_ID_TAKEN,   /* enrolment refused: our id is enrolled with another key; only reset leaves it */
} cap_ident_state_t;

#define CAP_IDENT_CERT_MAX 768   /* DER; a one-link leaf is 0.45-0.6 KB */
#define CAP_IDENT_CSR_MAX  256   /* DER; about 190 */
#define CAP_IDENT_SELF_MAX 384   /* DER; ours is 360-370, the scratch 8 more */
#define CAP_IDENT_ID_LEN   32    /* lowercase hex: the first 128 bits of SHA-256 over our DER SubjectPublicKeyInfo */

cap_ident_state_t cap_ident_state(void);

/* "none", "key-made", "claimed", "certified", "id-taken": what up/health carries. */
const char *cap_ident_state_name(void);

/* Make the key and its self-signed certificate unless they exist; a key that cannot be read is never replaced.
 * ESP_ERR_INVALID_STATE without a link (cap_tcp_up) and valid time: the RNG has true entropy only with the radio on.
 * Without time csr, cert_set and tls_acquire refuse too. Slow: off the UI task. */
esp_err_t cap_ident_make(void);

/* As make, but with no valid time the certificate starts at the floor (2026-01-01); the clock is left unset, so csr,
 * cert_set and tls_acquire still refuse. For a panel with no time source, after a wait for one. */
esp_err_t cap_ident_make_without_clock(void);

/* The panel's id, derived from its key (CAP_IDENT_ID_LEN). ESP_ERR_NOT_FOUND before the key: there is no other id. */
esp_err_t cap_ident_id(char out[CAP_IDENT_ID_LEN + 1]);

/* The id every broker client, session name and topic is built from (MQTT-ID guard). ESP_ERR_NOT_FOUND until the key
 * exists: callers wait and ask again, they do not stand in a name. ESP_ERR_NOT_ALLOWED, out empty: the id equals the
 * credential's `username`, and nothing may publish under it. */
esp_err_t cap_ident_mqtt_id(const char *username, char out[CAP_IDENT_ID_LEN + 1]);

/* The self-signed bootstrap certificate (DER), CN = issuer = the id; ESP_ERR_NOT_FOUND before make. NULL out: length
 * only. */
esp_err_t cap_ident_self(uint8_t *out, size_t cap, size_t *len);

/* The enrolment service refused our id as enrolled with another key: state ID_TAKEN, kept across reboots (mqtt-link
 * logs it on each), and no request (csr) is made again until reset makes a new key and so a new id. */
esp_err_t cap_ident_id_taken(void);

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
