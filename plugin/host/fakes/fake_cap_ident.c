/* @req SEC-10
 *
 * The `ident` capability's double: the real cap_ident.c over an in-memory backend.
 *
 * @double-uses-real plugin/caps/cap_ident/cap_ident.c
 */
#include "cap_ident.h"

#include <string.h>

#include "fakes.h"
#include "../../caps/cap_ident/ident_backend.h"

static bool    s_key, s_keystore;
static uint8_t s_pub[65], s_sig[64];
static uint8_t s_cert[CAP_IDENT_CERT_MAX];
static size_t  s_cert_len;
static int     s_made, s_wipes;
/* Stands for the key: a keystore-backed double never has it in RAM, so a test can look for it. */
static uint8_t s_secret[32];

esp_err_t ident_be_make(uint8_t pub[65])
{
    s_made++;
    s_key = true;
    memset(s_secret, 0x40 + s_made, sizeof s_secret);
    memset(s_pub, 0x04, 1);
    memset(s_pub + 1, 0x10 + s_made, 64);
    memcpy(pub, s_pub, 65);
    return ESP_OK;
}

esp_err_t ident_be_pub(uint8_t *pub)
{
    if (!s_key) {
        return ESP_ERR_NOT_FOUND;
    }
    if (pub) {
        memcpy(pub, s_pub, 65);
    }
    return ESP_OK;
}

esp_err_t ident_be_sign(const uint8_t *msg, size_t n, uint8_t sig[64])
{
    (void) msg;
    (void) n;
    if (!s_key) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(sig, s_sig, 64);
    return ESP_OK;
}

esp_err_t ident_be_key_der(uint8_t *out, size_t *len)
{
    if (!s_key) {
        return ESP_ERR_NOT_FOUND;
    }
    if (s_keystore) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (out) {
        memcpy(out, s_secret, sizeof s_secret);
    }
    *len = sizeof s_secret;
    return ESP_OK;
}

esp_err_t ident_be_cert_put(const uint8_t *der, size_t len)
{
    memcpy(s_cert, der, len);
    s_cert_len = len;
    return ESP_OK;
}

esp_err_t ident_be_cert_get(uint8_t *out, size_t *len)
{
    if (!s_cert_len) {
        return ESP_ERR_NOT_FOUND;
    }
    if (out) {
        memcpy(out, s_cert, s_cert_len);
    }
    *len = s_cert_len;
    return ESP_OK;
}

esp_err_t ident_be_wipe(void)
{
    s_wipes++;
    s_key = false;
    s_cert_len = 0;
    memset(s_secret, 0, sizeof s_secret);
    memset(s_pub, 0, sizeof s_pub);
    memset(s_cert, 0, sizeof s_cert);
    return ESP_OK;
}

void fake_ident_reset(void)
{
    cap_ident_tls_release();
    s_key = s_keystore = false;
    s_cert_len = 0;
    s_made = s_wipes = 0;
    memset(s_sig, 0x11, sizeof s_sig);
    memset(s_secret, 0, sizeof s_secret);
    (void) cap_ident_reset();
    s_wipes = 0;
}

void fake_ident_set_sig(const uint8_t sig[64])  { memcpy(s_sig, sig, 64); }
void fake_ident_keystore(bool on)               { s_keystore = on; }
int  fake_ident_made(void)                      { return s_made; }
int  fake_ident_wipes(void)                     { return s_wipes; }
const uint8_t *fake_ident_pub(void)             { return s_pub; }

bool fake_ident_holds(const void *needle, size_t n)
{
    const uint8_t *hay[] = {s_secret, s_pub, s_cert};
    const size_t   len[] = {sizeof s_secret, sizeof s_pub, sizeof s_cert};
    for (size_t h = 0; h < 3; h++) {
        for (size_t i = 0; i + n <= len[h]; i++) {
            if (memcmp(hay[h] + i, needle, n) == 0) {
                return true;
            }
        }
    }
    return false;
}

/* A certificate holding this key's SPKI, as an issuer would return it. */
size_t fake_ident_issue(uint8_t *out, size_t cap)
{
    static const uint8_t hdr[26] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
                                    0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
    if (cap < 200) {
        return 0;
    }
    memset(out, 0xc3, 200);
    out[0] = 0x30;
    memcpy(out + 40, hdr, sizeof hdr);
    memcpy(out + 40 + sizeof hdr, s_pub, 65);
    return 200;
}
