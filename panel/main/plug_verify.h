#pragma once
/* @req PLG-108 @req OTA-2 */
#include <stddef.h>
#include <stdint.h>

#include "psa/crypto.h"

typedef enum {
    PLUG_VERIFY_OK = 0,
    PLUG_VERIFY_UNSIGNED,        /* a native row without sig */
    PLUG_VERIFY_NO_KEY,          /* this image embeds no public key */
    PLUG_VERIFY_BAD_ROW,         /* a field missing or malformed */
    PLUG_VERIFY_BAD_SIGNATURE,   /* tampered row, or signed by another key */
    PLUG_VERIFY_BYTES_MISMATCH,  /* fetched bytes differ from the row */
} plug_verify_result_t;

typedef struct {
    const char *id;
    const char *kind;
    const char *version;
    const char *sha256_hex;
    uint32_t byte_count;
    const char *const *targets;
    size_t target_count;
    const char *const *requires;
    size_t require_count;
} plug_verify_row_t;

/* Python rows stay on tap and sha256; every other kind needs a sig that `key` (RSAPublicKey DER) verifies. */
plug_verify_result_t plug_verify_row(const plug_verify_row_t *row, const char *signature_hex,
                                     const uint8_t *key, size_t key_length);

/* An update manifest whose last line is `sig <hex>`, checked by `key` over every byte before that line, whose length
 * goes to `signed_length` (0 unless OK). @req OTA-2 */
plug_verify_result_t plug_verify_manifest(const char *body, size_t length, size_t *signed_length,
                                          const uint8_t *key, size_t key_length);

/* The public key this image embeds (PANEL_OTA_KEY builds only), or NULL. */
const uint8_t *plug_verify_image_key(size_t *key_length);

/* Fetched bytes are hashed as they stream, then compared to the (already verified) row. */
typedef struct {
    psa_hash_operation_t hash;
    uint32_t count;
} plug_verify_bytes_t;

void plug_verify_bytes_begin(plug_verify_bytes_t *bytes);
void plug_verify_bytes_add(plug_verify_bytes_t *bytes, const uint8_t *data, size_t length);
plug_verify_result_t plug_verify_bytes_end(plug_verify_bytes_t *bytes, const plug_verify_row_t *row);

const char *plug_verify_result_name(plug_verify_result_t result);
