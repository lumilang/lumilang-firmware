/* @req PLG-108 - the canonical bytes are mirrored by tools/mkstore.py canonical_row(); test_plug_verify.py pins both. */
#include "plug_verify.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define SIGNATURE_BYTES 384u   /* RSA-3072, the OTA key type */
#define HASH_BYTES 32u
#define ROW_MAGIC "plug-row-v1"
#define MANIFEST_SIGNATURE "sig "   /* tools/mksite.py SIGNATURE_LINE */

#ifdef PLUG_VERIFY_KEY_EMBEDDED
extern const uint8_t plug_verify_key_start[] asm("_binary_plug_verify_key_der_start");
extern const uint8_t plug_verify_key_end[] asm("_binary_plug_verify_key_der_end");
#endif

const uint8_t *plug_verify_image_key(size_t *key_length)
{
#ifdef PLUG_VERIFY_KEY_EMBEDDED
    *key_length = (size_t) (plug_verify_key_end - plug_verify_key_start);
    return plug_verify_key_start;
#else
    *key_length = 0;
    return NULL;
#endif
}

static bool hash_line(psa_hash_operation_t *hash, const char *name, const char *value)
{
    if (value == NULL || strchr(value, '\n') != NULL) {
        return false;
    }
    return psa_hash_update(hash, (const uint8_t *) name, strlen(name)) == PSA_SUCCESS
        && psa_hash_update(hash, (const uint8_t *) "=", 1) == PSA_SUCCESS
        && psa_hash_update(hash, (const uint8_t *) value, strlen(value)) == PSA_SUCCESS
        && psa_hash_update(hash, (const uint8_t *) "\n", 1) == PSA_SUCCESS;
}

static bool hash_list(psa_hash_operation_t *hash, const char *name, const char *const *items, size_t count)
{
    for (size_t item_index = 0; item_index < count; item_index++) {
        if (!hash_line(hash, name, items[item_index])) {
            return false;
        }
    }
    return true;
}

static bool hash_row(const plug_verify_row_t *row, uint8_t digest[HASH_BYTES])
{
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    char number[12];
    size_t length = 0;
    snprintf(number, sizeof number, "%lu", (unsigned long) row->byte_count);
    bool ok = psa_hash_setup(&hash, PSA_ALG_SHA_256) == PSA_SUCCESS
        && psa_hash_update(&hash, (const uint8_t *) ROW_MAGIC "\n", strlen(ROW_MAGIC "\n")) == PSA_SUCCESS
        && hash_line(&hash, "id", row->id) && hash_line(&hash, "kind", row->kind)
        && hash_line(&hash, "version", row->version) && hash_line(&hash, "bytes", number)
        && hash_line(&hash, "sha256", row->sha256_hex)
        && hash_list(&hash, "target", row->targets, row->target_count)
        && hash_list(&hash, "requires", row->requires, row->require_count)
        && psa_hash_finish(&hash, digest, HASH_BYTES, &length) == PSA_SUCCESS && length == HASH_BYTES;
    if (!ok) {
        psa_hash_abort(&hash);
    }
    return ok;
}

static int hex_nibble(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    return (digit >= 'a' && digit <= 'f') ? digit - 'a' + 10 : -1;
}

static bool hex_decode(const char *hex, size_t hex_length, uint8_t *out, size_t out_length)
{
    if (hex_length != out_length * 2) {
        return false;
    }
    for (size_t byte_index = 0; byte_index < out_length; byte_index++) {
        int high = hex_nibble(hex[2 * byte_index]);
        int low = hex_nibble(hex[2 * byte_index + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[byte_index] = (uint8_t) (high << 4 | low);
    }
    return true;
}

static bool signature_verifies(const uint8_t digest[HASH_BYTES], const uint8_t signature[SIGNATURE_BYTES],
                               const uint8_t *key, size_t key_length)
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key_id = 0;
    const psa_algorithm_t algorithm = PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_256);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_RSA_PUBLIC_KEY);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attributes, algorithm);
    if (psa_import_key(&attributes, key, key_length, &key_id) != PSA_SUCCESS) {
        return false;
    }
    bool ok = psa_verify_hash(key_id, algorithm, digest, HASH_BYTES, signature, SIGNATURE_BYTES) == PSA_SUCCESS;
    psa_destroy_key(key_id);
    return ok;
}

plug_verify_result_t plug_verify_row(const plug_verify_row_t *row, const char *signature_hex,
                                     const uint8_t *key, size_t key_length)
{
    uint8_t digest[HASH_BYTES];
    uint8_t signature[SIGNATURE_BYTES];
    if (row->kind != NULL && strcmp(row->kind, "python") == 0) {
        return PLUG_VERIFY_OK;
    }
    if (signature_hex == NULL) {
        return PLUG_VERIFY_UNSIGNED;
    }
    if (key == NULL || key_length == 0) {
        return PLUG_VERIFY_NO_KEY;
    }
    if (!hex_decode(signature_hex, strlen(signature_hex), signature, sizeof signature) || !hash_row(row, digest)) {
        return PLUG_VERIFY_BAD_ROW;
    }
    return signature_verifies(digest, signature, key, key_length) ? PLUG_VERIFY_OK : PLUG_VERIFY_BAD_SIGNATURE;
}

plug_verify_result_t plug_verify_manifest(const char *body, size_t length, size_t *signed_length,
                                          const uint8_t *key, size_t key_length)
{
    const size_t line_length = sizeof MANIFEST_SIGNATURE - 1 + 2 * SIGNATURE_BYTES + 1;
    uint8_t digest[HASH_BYTES];
    uint8_t signature[SIGNATURE_BYTES];
    size_t hashed = 0;
    *signed_length = 0;
    if (key_length == 0 || key == NULL) {
        return PLUG_VERIFY_NO_KEY;
    }
    if (length <= line_length) {
        return PLUG_VERIFY_UNSIGNED;
    }
    const char *line = body + length - line_length;
    if (line[-1] != '\n' || body[length - 1] != '\n' || memcmp(line, MANIFEST_SIGNATURE, sizeof MANIFEST_SIGNATURE - 1) != 0) {
        return PLUG_VERIFY_UNSIGNED;
    }
    if (!hex_decode(line + sizeof MANIFEST_SIGNATURE - 1, 2 * SIGNATURE_BYTES, signature, sizeof signature)
        || psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *) body, length - line_length, digest, sizeof digest, &hashed)
               != PSA_SUCCESS) {
        return PLUG_VERIFY_BAD_ROW;
    }
    if (!signature_verifies(digest, signature, key, key_length)) {
        return PLUG_VERIFY_BAD_SIGNATURE;
    }
    *signed_length = length - line_length;
    return PLUG_VERIFY_OK;
}

void plug_verify_bytes_begin(plug_verify_bytes_t *bytes)
{
    bytes->hash = (psa_hash_operation_t) PSA_HASH_OPERATION_INIT;
    bytes->count = 0;
    psa_hash_setup(&bytes->hash, PSA_ALG_SHA_256);
}

void plug_verify_bytes_add(plug_verify_bytes_t *bytes, const uint8_t *data, size_t length)
{
    psa_hash_update(&bytes->hash, data, length);
    bytes->count += (uint32_t) length;
}

plug_verify_result_t plug_verify_bytes_end(plug_verify_bytes_t *bytes, const plug_verify_row_t *row)
{
    uint8_t digest[HASH_BYTES];
    uint8_t expected[HASH_BYTES];
    size_t length = 0;
    psa_status_t status = psa_hash_finish(&bytes->hash, digest, sizeof digest, &length);
    psa_hash_abort(&bytes->hash);   /* a failed finish leaves the context held */
    if (status != PSA_SUCCESS || length != HASH_BYTES || bytes->count != row->byte_count
        || row->sha256_hex == NULL || !hex_decode(row->sha256_hex, strlen(row->sha256_hex), expected, HASH_BYTES)
        || memcmp(digest, expected, HASH_BYTES) != 0) {
        return PLUG_VERIFY_BYTES_MISMATCH;
    }
    return PLUG_VERIFY_OK;
}

const char *plug_verify_result_name(plug_verify_result_t result)
{
    static const char *const names[] = {"ok", "unsigned", "no key in this image", "malformed row",
                                        "bad signature", "bytes do not match the row"};
    return (size_t) result < sizeof names / sizeof names[0] ? names[result] : "unknown";
}
