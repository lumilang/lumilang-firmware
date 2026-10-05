/* @req SEC-10 */
#include "cap_ident.h"
#include "cap_time.h"
#include "ident_backend.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A synced clock earlier than this is a bogus reply, not time (2026-01-01). */
#ifndef CAP_IDENT_TIME_FLOOR
#define CAP_IDENT_TIME_FLOOR 1767225600
#endif

static bool s_claimed;       /* a CSR left this boot */
static uint8_t *s_hold;      /* [cert][key] lent to the transport; freed by release */
static size_t s_hold_len;

static bool time_ok(void)
{
    time_t t;
    return cap_time_now(&t) && t >= CAP_IDENT_TIME_FLOOR;
}

cap_ident_state_t cap_ident_state(void)
{
    size_t n = 0;
    if (ident_be_pub(NULL) != ESP_OK) {
        return CAP_IDENT_NONE;
    }
    if (ident_be_cert_get(NULL, &n) == ESP_OK) {
        return CAP_IDENT_CERTIFIED;
    }
    return s_claimed ? CAP_IDENT_CLAIMED : CAP_IDENT_KEY_MADE;
}

const char *cap_ident_state_name(void)
{
    static const char *const names[] = {"none", "key-made", "claimed", "certified"};
    return names[cap_ident_state()];
}

esp_err_t cap_ident_make(void)
{
    uint8_t pub[65];
    if (!time_ok()) {
        return ESP_ERR_INVALID_STATE;   /* Wi-Fi is up by now, which the RNG's entropy needs */
    }
    return ident_be_pub(pub) == ESP_OK ? ESP_OK : ident_be_make(pub);
}

/* --- DER, fixed shapes only: P-256 SPKI, a PKCS#10 request, ecdsa-with-SHA256 --- */

static const uint8_t SPKI_HDR[26] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
                                     0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
static const uint8_t SIG_ALG[12] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};

static void spki(uint8_t o[91], const uint8_t pub[65])
{
    memcpy(o, SPKI_HDR, sizeof SPKI_HDR);
    memcpy(o + sizeof SPKI_HDR, pub, 65);
}

/* Tag and length (< 256) at o; returns the header size. */
static size_t hdr(uint8_t *o, uint8_t tag, size_t len)
{
    o[0] = tag;
    if (len < 128) {
        o[1] = (uint8_t) len;
        return 2;
    }
    o[1] = 0x81;
    o[2] = (uint8_t) len;
    return 3;
}

static size_t der_int(uint8_t *o, const uint8_t v[32])
{
    size_t skip = 0;
    while (skip < 31 && v[skip] == 0) {
        skip++;
    }
    size_t pad = v[skip] >> 7;
    o[0] = 0x02;
    o[1] = (uint8_t) (32 - skip + pad);
    o[2] = 0;
    memcpy(o + 2 + pad, v + skip, 32 - skip);
    return 2 + pad + 32 - skip;
}

esp_err_t cap_ident_csr(uint8_t *out, size_t cap, size_t *len)
{
    if (!out || !len || cap < CAP_IDENT_CSR_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = cap_ident_make();   /* refuses without time */
    uint8_t pub[65], sig[64];
    if (e != ESP_OK || (e = ident_be_pub(pub)) != ESP_OK) {
        return e;
    }
    /* Built after a 3-byte outer header; moved down 1 in the rare case it needs 2. */
    uint8_t *info = out + 3, *p = info;
    static const uint8_t pre[] = {0x30, 0x62, 0x02, 0x01, 0x00, 0x30, 0x00};   /* version 0, empty subject */
    memcpy(p, pre, sizeof pre);
    p += sizeof pre;
    spki(p, pub);
    p += 91;
    *p++ = 0xa0;
    *p++ = 0x00;   /* no attributes */
    if ((e = ident_be_sign(info, (size_t) (p - info), sig)) != ESP_OK) {
        return e;
    }
    memcpy(p, SIG_ALG, sizeof SIG_ALG);
    p += sizeof SIG_ALG;
    uint8_t der[72];
    size_t n = der_int(der + 2, sig);
    n += der_int(der + 2 + n, sig + 32);
    der[0] = 0x30;
    der[1] = (uint8_t) n;
    *p++ = 0x03;
    *p++ = (uint8_t) (n + 3);
    *p++ = 0x00;
    memcpy(p, der, n + 2);
    p += n + 2;
    size_t body = (size_t) (p - info), h = hdr(out, 0x30, body);
    memmove(out + h, info, body);
    *len = h + body;
    s_claimed = true;
    memset(sig, 0, sizeof sig);
    return ESP_OK;
}

esp_err_t cap_ident_cert_set(const uint8_t *der, size_t len)
{
    uint8_t pub[65], want[91];
    if (!der || len < sizeof want || len > CAP_IDENT_CERT_MAX || der[0] != 0x30) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!time_ok() || ident_be_pub(pub) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    spki(want, pub);
    for (size_t i = 0; i + sizeof want <= len; i++) {
        if (memcmp(der + i, want, sizeof want) == 0) {
            return ident_be_cert_put(der, len);
        }
    }
    return ESP_ERR_INVALID_RESPONSE;
}

esp_err_t cap_ident_reset(void)
{
    s_claimed = false;
    return ident_be_wipe();
}

esp_err_t cap_ident_tls_acquire(cap_ident_tls_use_t use, void *ctx)
{
    size_t cl = 0, kl = 0;
    if (!use) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_hold || !time_ok() || ident_be_cert_get(NULL, &cl) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = ident_be_key_der(NULL, &kl);
    if (e == ESP_ERR_NOT_SUPPORTED) {
        kl = 0;
    } else if (e != ESP_OK) {
        return e;
    }
    uint8_t *b = malloc(cl + kl);
    if (!b) {
        return ESP_ERR_NO_MEM;
    }
    size_t cl2 = cl, kl2 = kl;
    if ((e = ident_be_cert_get(b, &cl2)) != ESP_OK || (kl && (e = ident_be_key_der(b + cl, &kl2)) != ESP_OK)) {
        memset(b, 0, cl + kl);
        free(b);
        return e;
    }
    s_hold = b;
    s_hold_len = cl + kl;
    use(ctx, b, cl, kl ? b + cl : NULL, kl);
    return ESP_OK;
}

void cap_ident_tls_release(void)
{
    if (s_hold) {
        memset(s_hold, 0, s_hold_len);
        free(s_hold);
        s_hold = NULL;
    }
}
