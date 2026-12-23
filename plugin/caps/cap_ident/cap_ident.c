/* @req SEC-10 @req DEV-40 */
#include "cap_ident.h"
#include "cap_tcp.h"
#include "cap_time.h"
#include "hex_text.h"
#include "ident_backend.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A synced clock earlier than this is a bogus reply, not time (2026-01-01). */
#ifndef CAP_IDENT_TIME_FLOOR
#define CAP_IDENT_TIME_FLOOR 1767225600
#endif

static bool s_claimed;       /* a CSR left this boot */
static bool s_taken;         /* refused this boot, should the flag not have reached NVS */
static uint8_t *s_hold;      /* [cert][key] lent to the transport; freed by release */
static size_t s_hold_len;

static bool time_ok(time_t *now)
{
    return cap_time_now(now) && *now >= CAP_IDENT_TIME_FLOOR;
}

static bool taken(void)
{
    size_t n = 0;
    return s_taken || ident_be_get("taken", NULL, &n) == ESP_OK;
}

cap_ident_state_t cap_ident_state(void)
{
    size_t n = 0;
    if (ident_be_pub(NULL) != ESP_OK) {
        return CAP_IDENT_NONE;
    }
    if (taken()) {
        return CAP_IDENT_ID_TAKEN;
    }
    if (ident_be_get("cert", NULL, &n) == ESP_OK) {
        return CAP_IDENT_CERTIFIED;
    }
    return s_claimed ? CAP_IDENT_CLAIMED : CAP_IDENT_KEY_MADE;
}

const char *cap_ident_state_name(void)
{
    static const char *const names[] = {"none", "key-made", "claimed", "certified", "id-taken"};
    return names[cap_ident_state()];
}

/* --- DER, fixed shapes only: P-256 SPKI, a PKCS#10 request, a v3 certificate, ecdsa-with-SHA256 --- */

static const uint8_t SPKI_HDR[26] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
                                     0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
static const uint8_t SIG_ALG[12] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};
/* Name { SET { commonName UTF8String(32) } }, the id appended. */
static const uint8_t CN_HDR[13] = {0x30, 0x2b, 0x31, 0x29, 0x30, 0x27, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, CAP_IDENT_ID_LEN};
/* [0] version v3; strict X.509 checkers (OpenSSL -x509_strict, Python 3.13's default) refuse a v1 self-signed one. */
static const uint8_t V3[5] = {0xa0, 0x03, 0x02, 0x01, 0x02};
/* [3] { basicConstraints critical CA:FALSE, keyUsage critical digitalSignature } */
static const uint8_t EXTS[34] = {0xa3, 0x20, 0x30, 0x1e, 0x30, 0x0c, 0x06, 0x03, 0x55, 0x1d, 0x13, 0x01, 0x01, 0xff,
                                 0x04, 0x02, 0x30, 0x00, 0x30, 0x0e, 0x06, 0x03, 0x55, 0x1d, 0x0f, 0x01, 0x01, 0xff,
                                 0x04, 0x04, 0x03, 0x02, 0x07, 0x80};
/* RFC 5280 4.1.2.5: no well-defined expiration date. */
static const uint8_t NOT_AFTER[17] = {0x18, 0x0f, '9', '9', '9', '9', '1', '2', '3', '1', '2', '3', '5', '9', '5', '9', 'Z'};

static void spki(uint8_t o[91], const uint8_t pub[65])
{
    memcpy(o, SPKI_HDR, sizeof SPKI_HDR);
    memcpy(o + sizeof SPKI_HDR, pub, 65);
}

/* The first 128 bits of SHA-256 over the DER SubjectPublicKeyInfo, as lowercase hex. */
static esp_err_t id_of(const uint8_t pub[65], char id[CAP_IDENT_ID_LEN + 1])
{
    uint8_t der[91], h[32];
    spki(der, pub);
    esp_err_t e = ident_be_sha256(der, sizeof der, h);
    _Static_assert(CAP_IDENT_ID_LEN == 2 * 16, "the id is 16 digest bytes as hex");
    if (e == ESP_OK) {
        hex_encode(h, CAP_IDENT_ID_LEN / 2, id);
    } else {
        id[0] = '\0';
    }
    return e;
}

esp_err_t cap_ident_id(char out[CAP_IDENT_ID_LEN + 1])
{
    uint8_t pub[65];
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    esp_err_t e = ident_be_pub(pub);
    return e == ESP_OK ? id_of(pub, out) : e;
}

/* The one name every broker client and topic builder uses; the credential's username is an account, never an id. */
esp_err_t cap_ident_mqtt_id(const char *username, char out[CAP_IDENT_ID_LEN + 1])
{
    esp_err_t found = cap_ident_id(out);
    if (found == ESP_OK && username && strcmp(username, out) == 0) {
        out[0] = '\0';
        return ESP_ERR_NOT_ALLOWED;
    }
    return found;
}

static bool holds(const uint8_t *hay, size_t n, const uint8_t *needle, size_t m)
{
    for (size_t i = 0; i + m <= n; i++) {
        if (memcmp(hay + i, needle, m) == 0) {
            return true;
        }
    }
    return false;
}

/* Tag and length (< 65,536) at o; returns the header size. */
static size_t hdr(uint8_t *o, uint8_t tag, size_t len)
{
    o[0] = tag;
    if (len < 128) {
        o[1] = (uint8_t) len;
        return 2;
    }
    if (len < 256) {
        o[1] = 0x81;
        o[2] = (uint8_t) len;
        return 3;
    }
    o[1] = 0x82;
    o[2] = (uint8_t) (len >> 8);
    o[3] = (uint8_t) len;
    return 4;
}

/* A header for the `len` bytes at body, written just before them; returns where it starts. */
static uint8_t *wrap(uint8_t *body, uint8_t tag, size_t len)
{
    uint8_t h[4];
    size_t n = hdr(h, tag, len);
    memcpy(body - n, h, n);
    return body - n;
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

/* signatureAlgorithm, then the BIT STRING holding SEQUENCE { r, s }; returns its size, at most 87. */
static size_t sig_tail(uint8_t *p, const uint8_t sig[64])
{
    uint8_t der[72];
    size_t n = der_int(der + 2, sig);
    n += der_int(der + 2 + n, sig + 32);
    der[0] = 0x30;
    der[1] = (uint8_t) n;
    memcpy(p, SIG_ALG, sizeof SIG_ALG);
    p[12] = 0x03;
    p[13] = (uint8_t) (n + 3);
    p[14] = 0x00;
    memcpy(p + 15, der, n + 2);
    return 15 + n + 2;
}

static size_t name_cn(uint8_t *o, const char id[CAP_IDENT_ID_LEN])
{
    memcpy(o, CN_HDR, sizeof CN_HDR);
    memcpy(o + sizeof CN_HDR, id, CAP_IDENT_ID_LEN);
    return sizeof CN_HDR + CAP_IDENT_ID_LEN;
}

/* UTCTime through 2049, GeneralizedTime after (RFC 5280 4.1.2.5); writes at most 17 bytes. */
static size_t der_time(uint8_t *o, time_t t)
{
    struct tm tm;
    char s[16];
    gmtime_r(&t, &tm);
    bool utc = tm.tm_year < 150;
    size_t n = strftime(s, sizeof s, utc ? "%y%m%d%H%M%SZ" : "%Y%m%d%H%M%SZ", &tm);
    o[0] = utc ? 0x17 : 0x18;
    o[1] = (uint8_t) n;
    memcpy(o + 2, s, n);
    return 2 + n;
}

/* Certificate v3 { serial = now, issuer = subject = CN=<id>, now .. 9999, our key, end entity }, self-signed, into `self`. */
static esp_err_t make_self(time_t now, const uint8_t pub[65], const char cn[CAP_IDENT_ID_LEN])
{
    uint8_t buf[CAP_IDENT_SELF_MAX], sig[64], serial[32] = {0};
    esp_err_t e;
    for (size_t i = 0; i < sizeof now; i++) {
        serial[31 - i] = (uint8_t) ((uint64_t) now >> (8 * i));
    }
    uint8_t *body = buf + 8, *p = body;   /* room for both headers in front */
    memcpy(p, V3, sizeof V3);
    p += sizeof V3;
    p += der_int(p, serial);
    memcpy(p, SIG_ALG, sizeof SIG_ALG);
    p += sizeof SIG_ALG;
    p += name_cn(p, cn);
    uint8_t *validity = p + 2;
    p = validity + der_time(validity, now);
    memcpy(p, NOT_AFTER, sizeof NOT_AFTER);
    p += sizeof NOT_AFTER;
    wrap(validity, 0x30, (size_t) (p - validity));
    p += name_cn(p, cn);
    spki(p, pub);
    p += 91;
    memcpy(p, EXTS, sizeof EXTS);
    p += sizeof EXTS;
    uint8_t *tbs = wrap(body, 0x30, (size_t) (p - body));
    if ((e = ident_be_sign(tbs, (size_t) (p - tbs), sig)) != ESP_OK) {
        return e;
    }
    p += sig_tail(p, sig);
    uint8_t *cert = wrap(tbs, 0x30, (size_t) (p - tbs));
    memset(sig, 0, sizeof sig);
    return ident_be_put("self", cert, (size_t) (p - cert));
}

/* ESP_OK: `self` names this id; ESP_ERR_NOT_FOUND: there is none, or it names something else (an earlier build's MAC). */
__attribute__((noinline)) static esp_err_t self_names(const char id[CAP_IDENT_ID_LEN])
{
    uint8_t der[CAP_IDENT_SELF_MAX], name[sizeof CN_HDR + CAP_IDENT_ID_LEN];
    size_t n = sizeof der;
    esp_err_t e = ident_be_get("self", der, &n);
    name_cn(name, id);
    return e != ESP_OK ? e : holds(der, n, name, sizeof name) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t make(bool clock_needed)
{
    uint8_t pub[65];
    char id[CAP_IDENT_ID_LEN + 1];
    time_t now;
    bool clock = time_ok(&now);
    /* The RNG is truly random only with the radio on (ESP-IDF "Random Number Generation"); a link says it is. */
    if (cap_tcp_up() != ESP_OK || (!clock && clock_needed)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!clock) {
        now = CAP_IDENT_TIME_FLOOR;
    }
    esp_err_t e = ident_be_pub(pub);
    if (e == ESP_ERR_NOT_FOUND) {
        e = ident_be_make(pub);
    }
    if (e != ESP_OK || (e = id_of(pub, id)) != ESP_OK) {
        return e;   /* a key that cannot be read is reported, never replaced */
    }
    e = self_names(id);
    return e == ESP_ERR_NOT_FOUND ? make_self(now, pub, id) : e;
}

esp_err_t cap_ident_make(void)
{
    return make(true);
}

esp_err_t cap_ident_make_without_clock(void)
{
    return make(false);
}

esp_err_t cap_ident_self(uint8_t *out, size_t cap, size_t *len)
{
    if (!len) {
        return ESP_ERR_INVALID_ARG;
    }
    *len = cap;
    return ident_be_get("self", out, len);
}

esp_err_t cap_ident_id_taken(void)
{
    static const uint8_t yes = 1;
    char id[CAP_IDENT_ID_LEN + 1];
    esp_err_t e = cap_ident_id(id);
    if (e != ESP_OK) {
        return e;
    }
    s_taken = true;   /* this boot's state says so even if NVS does not take it */
    return ident_be_put("taken", &yes, 1);
}

esp_err_t cap_ident_csr(uint8_t *out, size_t cap, size_t *len)
{
    if (!out || !len || cap < CAP_IDENT_CSR_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (taken()) {
        return ESP_ERR_NOT_ALLOWED;   /* the id is someone else's: asking again cannot change that */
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
    p += sig_tail(p, sig);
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
    time_t now;
    if (!der || len < sizeof want || len > CAP_IDENT_CERT_MAX || der[0] != 0x30) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!time_ok(&now) || ident_be_pub(pub) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    spki(want, pub);
    return holds(der, len, want, sizeof want) ? ident_be_put("cert", der, len) : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t cap_ident_reset(void)
{
    s_claimed = s_taken = false;
    return ident_be_wipe();
}

esp_err_t cap_ident_tls_acquire(cap_ident_tls_use_t use, void *ctx)
{
    size_t cl = 0, kl = 0;
    time_t now;
    if (!use) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_hold || !time_ok(&now) || ident_be_get("cert", NULL, &cl) != ESP_OK) {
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
    if ((e = ident_be_get("cert", b, &cl2)) != ESP_OK || (kl && (e = ident_be_key_der(b + cl, &kl2)) != ESP_OK)) {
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
