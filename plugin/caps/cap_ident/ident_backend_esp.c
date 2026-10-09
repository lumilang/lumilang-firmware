/* @req SEC-10 */
#include "ident_backend.h"

#include <string.h>

#include "nvs.h"
#include "psa/crypto.h"

#define NS "ident"
/* SEC1 ECPrivateKey for P-256, 121 bytes: the form esp-tls takes. */
#define KEY_LEN    121
#define KEY_D_AT   7    /* the 32-byte scalar */
#define KEY_PUB_AT 56   /* the 65-byte public point */
static const uint8_t SEC1_HEAD[KEY_D_AT] = {0x30, 0x77, 0x02, 0x01, 0x01, 0x04, 0x20};
static const uint8_t SEC1_MID[KEY_PUB_AT - KEY_D_AT - 32] = {0xa0, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d,
                                                              0x03, 0x01, 0x07, 0xa1, 0x44, 0x03, 0x42, 0x00};

static const psa_algorithm_t SIGN_ALG = PSA_ALG_ECDSA(PSA_ALG_SHA_256);

static esp_err_t open_ns(nvs_open_mode_t mode, nvs_handle_t *h)
{
    esp_err_t e = nvs_open(NS, mode, h);
    return e == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : e;
}

static esp_err_t blob_get(const char *name, uint8_t *out, size_t *len)
{
    nvs_handle_t h;
    esp_err_t e = open_ns(NVS_READONLY, &h);
    if (e == ESP_OK) {
        e = nvs_get_blob(h, name, out, len);
        nvs_close(h);
    }
    return e == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : e;
}

static esp_err_t blob_put(const char *name, const uint8_t *v, size_t n)
{
    nvs_handle_t h;
    esp_err_t e = open_ns(NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, name, v, n);
        e = e == ESP_OK ? nvs_commit(h) : e;
        nvs_close(h);
    }
    return e;
}

static void key_attrs(psa_key_attributes_t *at, psa_key_usage_t use)
{
    *at = psa_key_attributes_init();
    psa_set_key_type(at, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(at, 256);
    psa_set_key_usage_flags(at, use);
    psa_set_key_algorithm(at, SIGN_ALG);
}

esp_err_t ident_be_key_der(uint8_t *out, size_t *len)
{
    return blob_get("key", out, len);
}

/* NULL pub asks only whether a key exists, without reading any of it. */
esp_err_t ident_be_pub(uint8_t *pub)
{
    uint8_t der[KEY_LEN];
    size_t n = pub ? sizeof der : 0;
    esp_err_t e = blob_get("key", pub ? der : NULL, &n);
    if (e == ESP_OK && n != KEY_LEN) {
        e = ESP_ERR_INVALID_SIZE;
    }
    if (e == ESP_OK && pub) {
        memcpy(pub, der + KEY_PUB_AT, 65);
    }
    memset(der, 0, sizeof der);
    return e;
}

esp_err_t ident_be_make(uint8_t pub[65])
{
    psa_key_attributes_t at;
    psa_key_id_t id = 0;
    uint8_t der[KEY_LEN];
    size_t dn = 0, pn = 0;
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    key_attrs(&at, PSA_KEY_USAGE_EXPORT);
    if (psa_generate_key(&at, &id) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    memcpy(der, SEC1_HEAD, sizeof SEC1_HEAD);
    memcpy(der + KEY_D_AT + 32, SEC1_MID, sizeof SEC1_MID);
    bool ok = psa_export_key(id, der + KEY_D_AT, 32, &dn) == PSA_SUCCESS && dn == 32 &&
              psa_export_public_key(id, der + KEY_PUB_AT, 65, &pn) == PSA_SUCCESS && pn == 65;
    psa_destroy_key(id);
    esp_err_t e = ok ? blob_put("key", der, KEY_LEN) : ESP_FAIL;
    if (e == ESP_OK) {
        memcpy(pub, der + KEY_PUB_AT, 65);
    }
    memset(der, 0, sizeof der);
    return e;
}

esp_err_t ident_be_sign(const uint8_t *msg, size_t n, uint8_t sig[64])
{
    uint8_t der[KEY_LEN];
    size_t dn = sizeof der, sn = 0;
    psa_key_attributes_t at;
    psa_key_id_t id = 0;
    esp_err_t e = blob_get("key", der, &dn);
    if (e != ESP_OK) {
        return e;
    }
    key_attrs(&at, PSA_KEY_USAGE_SIGN_MESSAGE);
    e = ESP_FAIL;
    if (psa_crypto_init() == PSA_SUCCESS && psa_import_key(&at, der + KEY_D_AT, 32, &id) == PSA_SUCCESS) {
        e = psa_sign_message(id, SIGN_ALG, msg, n, sig, 64, &sn) == PSA_SUCCESS && sn == 64 ? ESP_OK : ESP_FAIL;
        psa_destroy_key(id);
    }
    memset(der, 0, sizeof der);
    return e;
}

esp_err_t ident_be_put(const char *name, const uint8_t *der, size_t len)
{
    return blob_put(name, der, len);
}

esp_err_t ident_be_get(const char *name, uint8_t *out, size_t *len)
{
    return blob_get(name, out, len);
}

esp_err_t ident_be_sha256(const uint8_t *msg, size_t n, uint8_t out[32])
{
    size_t len = 0;
    if (psa_crypto_init() != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    return psa_hash_compute(PSA_ALG_SHA_256, msg, n, out, 32, &len) == PSA_SUCCESS && len == 32 ? ESP_OK : ESP_FAIL;
}

/* NVS only marks entries erased: the old key stays in flash until its page is recycled. */
esp_err_t ident_be_wipe(void)
{
    nvs_handle_t h;
    esp_err_t e = open_ns(NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_erase_all(h);
        e = e == ESP_OK ? nvs_commit(h) : e;
        nvs_close(h);
    }
    return e;
}
