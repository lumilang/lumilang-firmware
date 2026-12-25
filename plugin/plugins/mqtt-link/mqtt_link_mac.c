/* @req SEC-36. HMAC-SHA256 through PSA, which the image links for TLS: the key lives only for the call. */
#include "mqtt_link_join.h"

#include <string.h>

#include "psa/crypto.h"

/* Signs into `mac`, or with `expected` verifies against it. */
static bool mac_run(const char *key, const char *const *parts, size_t count, uint8_t mac[32], const uint8_t *expected)
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_algorithm_t algorithm = PSA_ALG_HMAC(PSA_ALG_SHA_256);
    psa_set_key_algorithm(&attributes, algorithm);
    psa_set_key_usage_flags(&attributes, expected ? PSA_KEY_USAGE_VERIFY_MESSAGE : PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_key_id_t key_id;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_import_key(&attributes, (const uint8_t *) key, strlen(key), &key_id) != PSA_SUCCESS) {
        return false;
    }
    psa_mac_operation_t operation = PSA_MAC_OPERATION_INIT;
    bool made = (expected ? psa_mac_verify_setup(&operation, key_id, algorithm)
                          : psa_mac_sign_setup(&operation, key_id, algorithm)) == PSA_SUCCESS;
    for (size_t index = 0; made && index < count; index++) {
        made = (!index || psa_mac_update(&operation, (const uint8_t *) ".", 1) == PSA_SUCCESS) &&
               psa_mac_update(&operation, (const uint8_t *) parts[index], strlen(parts[index])) == PSA_SUCCESS;
    }
    size_t written = 0;
    made = made && (expected ? psa_mac_verify_finish(&operation, expected, 32)
                             : psa_mac_sign_finish(&operation, mac, 32, &written)) == PSA_SUCCESS;
    psa_mac_abort(&operation);
    psa_destroy_key(key_id);
    return made;
}

bool join_mac(const char *key, const char *const *parts, size_t count, uint8_t mac[32])
{
    return mac_run(key, parts, count, mac, NULL);
}

bool join_mac_verify(const char *key, const char *const *parts, size_t count, const uint8_t mac[32])
{
    return mac_run(key, parts, count, NULL, mac);
}
