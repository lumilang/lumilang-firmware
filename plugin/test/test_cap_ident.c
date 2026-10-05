/* @req SEC-10
 *
 * The identity capability's rules over the double's in-memory key store (the real cap_ident.c). The signature is
 * the double's: a request is checked for shape here, and for validity on a QEMU boot (openssl req -verify).
 */
#include <stdio.h>
#include <string.h>

#include "cap_ident.h"
#include "esp_log.h"
#include "fakes.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;

#define T_NOW 1800000000

static int fails, checks;
static void ok(int c, const char *what)
{
    checks++;
    if (!c) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

typedef struct { const uint8_t *info, *ri, *si; size_t rn, sn; } csr_t;

/* One DER TLV at p: tag, content and length; returns the position after it, NULL if it does not fit in end. */
static const uint8_t *tlv(const uint8_t *p, const uint8_t *end, int *tag, const uint8_t **v, size_t *n)
{
    size_t len = p[1], h = 2;
    if (p + 2 > end || len > 0x81) {
        return NULL;
    }
    if (len == 0x81) {
        len = p[2];
        h = 3;
    }
    *tag = p[0];
    *v = p + h;
    *n = len;
    return p + h + len <= end ? p + h + len : NULL;
}

/* CertificationRequest { info(98), ecdsa-with-SHA256, BIT STRING { SEQUENCE { INTEGER r, INTEGER s } } }. */
static bool parse_csr(const uint8_t *csr, size_t n, csr_t *o)
{
    static const uint8_t alg[12] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};
    int tag;
    const uint8_t *v, *end = csr + n, *p, *bs, *sv;
    size_t vn, bn, sn;
    if (tlv(csr, end, &tag, &v, &vn) != end || tag != 0x30) {
        return false;
    }
    end = v + vn;
    p = tlv(v, end, &tag, &o->info, &vn);
    if (!p || tag != 0x30 || vn != 98 || memcmp(p, alg, sizeof alg) != 0) {
        return false;
    }
    p = tlv(p + sizeof alg, end, &tag, &bs, &bn);
    if (p != end || tag != 0x03 || bs[0] != 0 || tlv(bs + 1, bs + bn, &tag, &sv, &sn) != bs + bn) {
        return false;
    }
    p = tlv(sv, sv + sn, &tag, &o->ri, &o->rn);
    return p && tag == 0x02 && tlv(p, sv + sn, &tag, &o->si, &o->sn) == sv + sn && tag == 0x02;
}

/* An INTEGER's 32-byte big-endian value, and whether its encoding was minimal and non-negative. */
static bool unint(const uint8_t *v, size_t n, uint8_t out[32])
{
    bool minimal = !(v[0] & 0x80) && (n == 1 || v[0] != 0 || (v[1] & 0x80));
    size_t skip = n > 32 ? n - 32 : 0;
    memset(out, 0, 32);
    memcpy(out + 32 - (n - skip), v + skip, n - skip);
    return minimal;
}

static void csr_shape(const uint8_t r[32], const uint8_t s[32], const char *what)
{
    uint8_t sig[64], csr[CAP_IDENT_CSR_MAX], back[64];
    size_t n = 0;
    csr_t c;
    memcpy(sig, r, 32);
    memcpy(sig + 32, s, 32);
    fake_ident_set_sig(sig);
    ok(cap_ident_csr(csr, sizeof csr, &n) == ESP_OK, what);
    ok(parse_csr(csr, n, &c), "it parses as a PKCS#10 request with ecdsa-with-SHA256");
    ok(memcmp(c.info, "\x02\x01\x00\x30\x00", 5) == 0, "version 0 and an empty subject: the issuer chooses it");
    ok(memcmp(c.info + 5 + 26, fake_ident_pub(), 65) == 0, "our public key is in the SPKI");
    ok(memcmp(c.info + 5 + 91, "\xa0\x00", 2) == 0, "and there are no attributes");
    ok(unint(c.ri, c.rn, back) && unint(c.si, c.sn, back + 32) == 1 && memcmp(back, sig, 64) == 0,
       "r and s are minimal non-negative INTEGERs that round-trip");
}

static void test_without_time(void)
{
    uint8_t csr[CAP_IDENT_CSR_MAX];
    size_t n = 0;

    ok(cap_ident_state() == CAP_IDENT_NONE && !strcmp(cap_ident_state_name(), "none"), "a new panel has no identity");
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "no clock registered: no key");
    fake_captime_provide_defaults();
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "asked nothing: no key");
    fake_captime_waiting();
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "asked, no answer: no key");
    ok(cap_ident_csr(csr, sizeof csr, &n) == ESP_ERR_INVALID_STATE, "and no request");
    fake_captime_answers(1700000000);
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "a synced clock before the floor is not time");
    ok(fake_ident_made() == 0 && cap_ident_state() == CAP_IDENT_NONE, "no key was made without time");
}

static void test_request(void)
{
    uint8_t csr[CAP_IDENT_CSR_MAX], r[32], s[32];
    size_t n = 0;

    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK && cap_ident_state() == CAP_IDENT_KEY_MADE, "with time, a key");
    ok(cap_ident_make() == ESP_OK && fake_ident_made() == 1, "making again keeps the key");
    memset(r, 0x22, 32);
    memset(s, 0x33, 32);
    csr_shape(r, s, "a request");
    ok(cap_ident_state() == CAP_IDENT_CLAIMED && !strcmp(cap_ident_state_name(), "claimed"), "which claims");
    memset(r, 0xf0, 32);
    memset(s, 0x7f, 32);
    csr_shape(r, s, "a request whose r has the high bit (needs a pad byte)");
    memset(r, 0, 32);
    r[31] = 5;
    memset(s, 0, 32);
    s[30] = 0x80;
    csr_shape(r, s, "a request with leading zeros stripped");
    ok(cap_ident_csr(csr, 100, &n) == ESP_ERR_INVALID_ARG, "a short buffer is refused");
}

static void test_certificate(void)
{
    uint8_t cert[CAP_IDENT_CERT_MAX], other[CAP_IDENT_CERT_MAX];
    size_t cn = fake_ident_issue(cert, sizeof cert);

    memcpy(other, cert, cn);
    other[40 + 26 + 10] ^= 1;
    ok(cap_ident_cert_set(other, cn) == ESP_ERR_INVALID_RESPONSE, "a certificate for a different key is refused");
    ok(cap_ident_state() == CAP_IDENT_CLAIMED, "and changes nothing");
    fake_captime_waiting();
    ok(cap_ident_cert_set(cert, cn) == ESP_ERR_INVALID_STATE, "so is any certificate without time");
    fake_captime_answers(T_NOW);
    ok(cap_ident_cert_set(cert, cn) == ESP_OK && cap_ident_state() == CAP_IDENT_CERTIFIED, "ours is stored");
    ok(!strcmp(cap_ident_state_name(), "certified"), "and certified shows");
}

static void use_it(void *ctx, const uint8_t *c, size_t cl, const uint8_t *k, size_t kl)
{
    int *seen = ctx;
    (void) c;
    seen[0] = (int) cl;
    seen[1] = k ? (int) kl : -1;
}

static void test_hook(void)
{
    int seen[2] = {0, 0};

    ok(cap_ident_tls_acquire(use_it, seen) == ESP_OK, "the hook lends the certificate and key");
    ok(seen[0] > 0 && seen[1] > 0, "both are there");
    ok(cap_ident_tls_acquire(use_it, seen) == ESP_ERR_INVALID_STATE, "to one holder at a time");
    cap_ident_tls_release();
    fake_captime_waiting();
    ok(cap_ident_tls_acquire(use_it, seen) == ESP_ERR_INVALID_STATE, "and not without time");
    fake_captime_answers(T_NOW);
    fake_ident_keystore(true);
    ok(cap_ident_tls_acquire(use_it, seen) == ESP_OK, "a key that is never in RAM is still lent");
    ok(seen[1] == -1, "as NULL, which a transport must refuse");
    cap_ident_tls_release();
    fake_ident_keystore(false);
}

static void test_reset(void)
{
    uint8_t old_pub[65];

    memcpy(old_pub, fake_ident_pub(), 65);
    fake_captime_reset();
    ok(cap_ident_reset() == ESP_OK && cap_ident_state() == CAP_IDENT_NONE, "reset wipes with no time");
    ok(!fake_ident_holds(old_pub + 1, 64), "no byte of the old key survives in the store");
    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK, "the next key is made");
    ok(memcmp(fake_ident_pub(), old_pub, 65) != 0, "and is a different one");
    ok(cap_ident_state() == CAP_IDENT_KEY_MADE, "starting again at key-made, not claimed");
}

int main(void)
{
    fake_reset_all();
    test_without_time();
    test_request();
    test_certificate();
    test_hook();
    test_reset();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
