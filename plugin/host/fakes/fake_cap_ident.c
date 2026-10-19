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
static uint8_t s_cert[CAP_IDENT_CERT_MAX], s_self[CAP_IDENT_SELF_MAX], s_taken[1];
static size_t  s_cert_len, s_self_len, s_taken_len;
static int     s_made, s_wipes, s_signs;
static esp_err_t s_pub_err;   /* what reading the key answers instead, when set */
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
    if (s_pub_err != ESP_OK) {
        return s_pub_err;
    }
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
    s_signs++;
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

/* "cert", "self" or "taken"; anything else is a test bug. */
static uint8_t *slot(const char *name, size_t **len, size_t *cap)
{
    if (strcmp(name, "taken") == 0) {
        *len = &s_taken_len;
        *cap = sizeof s_taken;
        return s_taken;
    }
    bool self = strcmp(name, "self") == 0;
    *len = self ? &s_self_len : &s_cert_len;
    *cap = self ? sizeof s_self : sizeof s_cert;
    return self ? s_self : s_cert;
}

esp_err_t ident_be_put(const char *name, const uint8_t *der, size_t len)
{
    size_t *n, cap;
    uint8_t *b = slot(name, &n, &cap);
    if (len > cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(b, der, len);
    *n = len;
    return ESP_OK;
}

/* As nvs_get_blob: NULL out answers the length; a short buffer is refused. */
esp_err_t ident_be_get(const char *name, uint8_t *out, size_t *len)
{
    size_t *n, cap;
    const uint8_t *b = slot(name, &n, &cap);
    if (!*n) {
        return ESP_ERR_NOT_FOUND;
    }
    if (out && *len < *n) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (out) {
        memcpy(out, b, *n);
    }
    *len = *n;
    return ESP_OK;
}

/* A real SHA-256 (FIPS 180-4): the host has no libcrypto headers; test_cap_ident checks it against FIPS's "abc". */
static uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void sha_block(uint32_t h[8], const uint8_t *b)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t) b[4 * i] << 24 | (uint32_t) b[4 * i + 1] << 16 | (uint32_t) b[4 * i + 2] << 8 | b[4 * i + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3;
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) {
        h[i] += v[i];
    }
}

esp_err_t ident_be_sha256(const uint8_t *msg, size_t n, uint8_t out[32])
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t last[128] = {0};
    size_t full = n / 64 * 64, rest = n - full, tail = rest < 56 ? 64 : 128;
    for (size_t i = 0; i < full; i += 64) {
        sha_block(h, msg + i);
    }
    memcpy(last, msg + full, rest);
    last[rest] = 0x80;
    for (int i = 0; i < 8; i++) {
        last[tail - 1 - i] = (uint8_t) ((uint64_t) n * 8 >> (8 * i));
    }
    for (size_t i = 0; i < tail; i += 64) {
        sha_block(h, last + i);
    }
    for (int i = 0; i < 32; i++) {
        out[i] = (uint8_t) (h[i / 4] >> (24 - 8 * (i % 4)));
    }
    return ESP_OK;
}

esp_err_t ident_be_wipe(void)
{
    s_wipes++;
    s_key = false;
    s_cert_len = s_self_len = s_taken_len = 0;
    memset(s_secret, 0, sizeof s_secret);
    memset(s_pub, 0, sizeof s_pub);
    memset(s_cert, 0, sizeof s_cert);
    memset(s_self, 0, sizeof s_self);
    return ESP_OK;
}

void fake_ident_reset(void)
{
    cap_ident_tls_release();
    s_key = s_keystore = false;
    s_pub_err = ESP_OK;
    s_cert_len = s_self_len = s_taken_len = 0;
    s_made = s_wipes = s_signs = 0;
    memset(s_sig, 0x11, sizeof s_sig);
    memset(s_secret, 0, sizeof s_secret);
    (void) cap_ident_reset();
    s_wipes = 0;
}

void fake_ident_set_sig(const uint8_t sig[64])  { memcpy(s_sig, sig, 64); }
void fake_ident_keystore(bool on)               { s_keystore = on; }
int  fake_ident_made(void)                      { return s_made; }
int  fake_ident_signs(void)                     { return s_signs; }
void fake_ident_pub_fails(esp_err_t e)          { s_pub_err = e; }
int  fake_ident_wipes(void)                     { return s_wipes; }
const uint8_t *fake_ident_pub(void)             { return s_pub; }
void fake_ident_set_pub(const uint8_t pub[65])  { s_key = true; memcpy(s_pub, pub, 65); }

/* A panel that has booted before: it holds a key (P-256's base point G, whose id openssl gave), so its id is FAKE_IDENT_ID with no clock. */
void fake_ident_provision(void)
{
    static const uint8_t generator[65] = {
        0x04, 0x6b, 0x17, 0xd1, 0xf2, 0xe1, 0x2c, 0x42, 0x47, 0xf8, 0xbc, 0xe6, 0xe5, 0x63, 0xa4, 0x40, 0xf2, 0x77, 0x03,
        0x7d, 0x81, 0x2d, 0xeb, 0x33, 0xa0, 0xf4, 0xa1, 0x39, 0x45, 0xd8, 0x98, 0xc2, 0x96, 0x4f, 0xe3, 0x42, 0xe2, 0xfe,
        0x1a, 0x7f, 0x9b, 0x8e, 0xe7, 0xeb, 0x4a, 0x7c, 0x0f, 0x9e, 0x16, 0x2b, 0xce, 0x33, 0x57, 0x6b, 0x31, 0x5e, 0xce,
        0xcb, 0xb6, 0x40, 0x68, 0x37, 0xbf, 0x51, 0xf5};
    fake_ident_set_pub(generator);
}

bool fake_ident_holds(const void *needle, size_t n)
{
    const uint8_t *hay[] = {s_secret, s_pub, s_cert, s_self};
    const size_t   len[] = {sizeof s_secret, sizeof s_pub, sizeof s_cert, sizeof s_self};
    for (size_t h = 0; h < 4; h++) {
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
