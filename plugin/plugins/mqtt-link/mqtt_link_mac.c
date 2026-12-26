/* @req SEC-36. HMAC-SHA256 through PSA, which the image links for TLS: the key lives only for the call. */
#include "mqtt_link_join.h"

#include "mbedtls/platform_util.h"
#include "psa/crypto.h"

void join_wipe(void *secret, size_t length)
{
    mbedtls_platform_zeroize(secret, length);
}

bool join_sha256(const void *bytes, size_t length, uint8_t hash[32])
{
    size_t made = 0;
    return psa_crypto_init() == PSA_SUCCESS && psa_hash_compute(PSA_ALG_SHA_256, bytes, length, hash, 32, &made) == PSA_SUCCESS;
}

bool join_key_import(uint16_t type, uint32_t algorithm, uint32_t usage, const uint8_t *key, size_t length, uint32_t *id)
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, type);
    psa_set_key_algorithm(&attributes, algorithm);
    psa_set_key_usage_flags(&attributes, usage);
    return psa_crypto_init() == PSA_SUCCESS && psa_import_key(&attributes, key, length, id) == PSA_SUCCESS;
}

bool join_mac(const uint8_t *key, size_t key_length, const void *text, size_t length, uint8_t mac[32])
{
    psa_key_id_t key_id;
    size_t made = 0;
    if (!join_key_import(PSA_KEY_TYPE_HMAC, PSA_ALG_HMAC(PSA_ALG_SHA_256), PSA_KEY_USAGE_SIGN_MESSAGE, key, key_length, &key_id)) {
        return false;
    }
    bool good = psa_mac_compute(key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256), text, length, mac, 32, &made) == PSA_SUCCESS;
    psa_destroy_key(key_id);
    return good;
}
