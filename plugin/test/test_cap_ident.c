/* @req SEC-10
 *
 * The identity capability's rules over the double's in-memory key store (the real cap_ident.c). The signature is
 * the double's: a request is checked for shape here, and for validity on a QEMU boot (openssl req -verify).
 */
#define _GNU_SOURCE   /* memmem */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cap_ident.h"
#include "esp_log.h"
#include "fakes.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;

#define T_NOW 1800000000
#define TIME_FLOOR 1767225600   /* CAP_IDENT_TIME_FLOOR */

static int fails, checks;
static void ok(int c, const char *what)
{
    checks++;
    if (!c) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static const uint8_t SIG_ALG[12] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};

typedef struct { const uint8_t *info, *ri, *si; size_t rn, sn; } csr_t;

/* One DER TLV at p: tag, content and length; returns the position after it, NULL if it does not fit in end. */
static const uint8_t *tlv(const uint8_t *p, const uint8_t *end, int *tag, const uint8_t **v, size_t *n)
{
    size_t len = p[1], h = 2;
    if (p + 2 > end || len > 0x82) {
        return NULL;
    }
    if (len == 0x81) {
        len = p[2];
        h = 3;
    } else if (len == 0x82) {
        len = (size_t) p[2] << 8 | p[3];
        h = 4;
    }
    *tag = p[0];
    *v = p + h;
    *n = len;
    return p + h + len <= end ? p + h + len : NULL;
}

/* CertificationRequest { info(98), ecdsa-with-SHA256, BIT STRING { SEQUENCE { INTEGER r, INTEGER s } } }. */
static bool parse_csr(const uint8_t *csr, size_t n, csr_t *o)
{
    int tag;
    const uint8_t *v, *end = csr + n, *p, *bs, *sv;
    size_t vn, bn, sn;
    if (tlv(csr, end, &tag, &v, &vn) != end || tag != 0x30) {
        return false;
    }
    end = v + vn;
    p = tlv(v, end, &tag, &o->info, &vn);
    if (!p || tag != 0x30 || vn != 98 || memcmp(p, SIG_ALG, sizeof SIG_ALG) != 0) {
        return false;
    }
    p = tlv(p + sizeof SIG_ALG, end, &tag, &bs, &bn);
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
    char id[CAP_IDENT_ID_LEN + 1] = "x";
    size_t n = 0;

    ok(cap_ident_state() == CAP_IDENT_NONE && !strcmp(cap_ident_state_name(), "none"), "a new panel has no identity");
    ok(cap_ident_id(id) == ESP_ERR_NOT_FOUND && !id[0], "and no id: nothing stands in for it");
    fake_captime_answers(T_NOW);
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "time but no link (no Wi-Fi, the RNG not truly random): no key");
    ok(cap_ident_csr(csr, sizeof csr, &n) == ESP_ERR_INVALID_STATE, "and no request");
    ok(cap_ident_id(id) == ESP_ERR_NOT_FOUND && fake_ident_made() == 0, "and still no id");
    fake_tcp_set_up(ESP_OK);
    fake_captime_reset();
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

#define NAME_LEN (13 + CAP_IDENT_ID_LEN)
static uint8_t s_name[NAME_LEN];   /* Name { SET { CN UTF8String(32) } } for the current id */

static void name_of_id(void)
{
    static const uint8_t h[13] = {0x30, 0x2b, 0x31, 0x29, 0x30, 0x27, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, 0x20};
    char id[CAP_IDENT_ID_LEN + 1];
    ok(cap_ident_id(id) == ESP_OK && strlen(id) == CAP_IDENT_ID_LEN, "the panel has an id");
    memcpy(s_name, h, 13);
    memcpy(s_name + 13, id, CAP_IDENT_ID_LEN);
}

/* Validity { notBefore = the time it was made, notAfter = 99991231235959Z }. */
static void validity_shape(const uint8_t *v, size_t vn, const char *not_before)
{
    const uint8_t *nb, *na, *next;
    size_t nbn, nan;
    int tag;
    next = tlv(v, v + vn, &tag, &nb, &nbn);
    ok(next && tag == (strlen(not_before) == 13 ? 0x17 : 0x18) && nbn == strlen(not_before) &&
       !memcmp(nb, not_before, nbn), "valid from the time it was made");
    next = next ? tlv(next, v + vn, &tag, &na, &nan) : NULL;
    ok(next == v + vn && tag == 0x18 && nan == 15 && !memcmp(na, "99991231235959Z", 15),
       "to 99991231235959Z: no expiry");
}

/* TBS { [0] v3, serial, alg, issuer, validity, subject, SPKI, [3] extensions }. */
static void tbs_shape(const uint8_t *tbs, size_t tn, time_t t, const char *not_before)
{
    uint8_t want[32] = {0}, back[32];
    const uint8_t *f, *sv, *v;
    size_t sn, vn;
    int tag;
    for (size_t i = 0; i < sizeof t; i++) {
        want[31 - i] = (uint8_t) ((uint64_t) t >> (8 * i));
    }
    ok(!memcmp(tbs, "\xa0\x03\x02\x01\x02", 5), "v3");
    f = tlv(tbs + 5, tbs + tn, &tag, &sv, &sn);
    ok(f && tag == 0x02 && unint(sv, sn, back) && !memcmp(back, want, 32), "the serial is the time it was made");
    name_of_id();
    ok(f && !memcmp(f, SIG_ALG, 12) && !memcmp(f + 12, s_name, NAME_LEN), "the TBS algorithm, the issuer CN=<id>");
    f = f ? tlv(f + 12 + NAME_LEN, tbs + tn, &tag, &v, &vn) : NULL;
    if (!f) {
        ok(false, "a validity follows");
        return;
    }
    validity_shape(v, vn, not_before);
    ok(f + NAME_LEN + 91 + 34 == tbs + tn && !memcmp(f, s_name, NAME_LEN), "the subject is the issuer");
    ok(!memcmp(f + NAME_LEN + 26, fake_ident_pub(), 65), "the SPKI holds our key");
    ok(!memcmp(f + NAME_LEN + 91, "\xa3\x20\x30\x1e\x30\x0c\x06\x03\x55\x1d\x13\x01\x01\xff\x04\x02\x30\x00", 18),
       "and it is an end entity: basicConstraints critical CA:FALSE, then keyUsage");
}

/* Certificate { TBS, ecdsa-with-SHA256, BIT STRING }. */
static void self_shape(time_t t, const char *not_before, const char *what)
{
    uint8_t der[CAP_IDENT_SELF_MAX];
    const uint8_t *end, *v, *tbs, *f, *bs;
    size_t n = 0, vn, tn, bn;
    int tag;
    ok(cap_ident_self(der, sizeof der, &n) == ESP_OK, what);
    end = der + n;
    ok(tlv(der, end, &tag, &v, &vn) == end && tag == 0x30, "it is one DER SEQUENCE");
    f = tlv(v, end, &tag, &tbs, &tn);
    ok(f && tag == 0x30 && !memcmp(f, SIG_ALG, 12), "a TBS, then ecdsa-with-SHA256");
    ok(f && tlv(f + 12, end, &tag, &bs, &bn) == end && tag == 0x03 && bs[0] == 0, "then the signature");
    if (f) {
        tbs_shape(tbs, tn, t, not_before);
    }
}

esp_err_t ident_be_sha256(const uint8_t *msg, size_t n, uint8_t out[32]);
esp_err_t ident_be_put(const char *name, const uint8_t *der, size_t len);

static void hex(char *o, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(o + 2 * i, "%02x", b[i]);
    }
}

/* The id is the first 128 bits of SHA-256 over the DER SPKI, as `openssl pkey -pubin -outform DER | sha256sum` says. */
static void test_id(void)
{
    /* The P-256 base point G as a public key: its id was taken with openssl, and lumilang-fleet-api's test uses it too. */
    uint8_t h[32], self[CAP_IDENT_SELF_MAX];
    char got[65], id[CAP_IDENT_ID_LEN + 1], again[CAP_IDENT_ID_LEN + 1];
    size_t n = sizeof self;

    ident_be_sha256((const uint8_t *) "abc", 3, h);
    hex(got, h, 32);
    ok(!strcmp(got, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "the double's SHA-256 is FIPS 180-4's");
    fake_ident_provision();
    ok(cap_ident_id(id) == ESP_OK && !strcmp(id, "5cd252fb0ce8932436faf8ccd1040981"), "a known key gives its known id");
    fake_ident_reset();

    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK && cap_ident_id(id) == ESP_OK, "made after the link and the clock, with an id");
    ok(cap_ident_make() == ESP_OK && cap_ident_id(again) == ESP_OK && !strcmp(id, again) && fake_ident_made() == 1,
       "made again, as on every boot: the same key, the same id");
    ok(cap_ident_self(self, sizeof self, &n) == ESP_OK && memmem(self, n, id, CAP_IDENT_ID_LEN), "the certificate names it");
    ok(!memmem(self, n, "240ac412abcd", 12) && !memmem(self, n, "\x24\x0a\xc4\x12\xab\xcd", 6), "and no MAC, in hex or raw");

    /* What an earlier build stored: CN = a MAC. The next make replaces it, with the same key. */
    int signs = fake_ident_signs();
    for (uint8_t *at; (at = memmem(self, n, id, CAP_IDENT_ID_LEN));) {
        memcpy(at, "240ac412abcd240ac412abcd240ac412", CAP_IDENT_ID_LEN);
    }
    ok(ident_be_put("self", self, n) == ESP_OK && cap_ident_make() == ESP_OK, "a certificate naming something else");
    n = sizeof self;
    ok(fake_ident_signs() == signs + 1 && fake_ident_made() == 1 && cap_ident_self(self, sizeof self, &n) == ESP_OK &&
       memmem(self, n, id, CAP_IDENT_ID_LEN), "is made again for our id, the key kept");
    fake_ident_reset();
}

static void test_taken(void)
{
    uint8_t csr[CAP_IDENT_CSR_MAX];
    char id[CAP_IDENT_ID_LEN + 1], old[CAP_IDENT_ID_LEN + 1];
    size_t n = 0;

    ok(cap_ident_id_taken() == ESP_ERR_NOT_FOUND, "no id, nothing to refuse");
    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK && cap_ident_id(old) == ESP_OK, "a key and an id");
    ok(cap_ident_id_taken() == ESP_OK, "the service says another key holds it");
    ok(cap_ident_state() == CAP_IDENT_ID_TAKEN && !strcmp(cap_ident_state_name(), "id-taken"), "and in the state");
    ok(cap_ident_csr(csr, sizeof csr, &n) == ESP_ERR_NOT_ALLOWED && fake_ident_signs() == 1,
       "no request is made again: nothing retries");
    ok(cap_ident_make() == ESP_OK && cap_ident_state() == CAP_IDENT_ID_TAKEN, "a reboot's make keeps it");
    ok(cap_ident_reset() == ESP_OK && cap_ident_make() == ESP_OK && cap_ident_id(id) == ESP_OK && strcmp(id, old),
       "reset: a new key, a new id");
    ok(cap_ident_state() == CAP_IDENT_KEY_MADE && cap_ident_csr(csr, sizeof csr, &n) == ESP_OK, "which may enrol");
    fake_ident_reset();
}

static void test_self(void)
{
    uint8_t der[CAP_IDENT_SELF_MAX];
    size_t n = 0;
    int signs;

    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK, "with time, a key and its certificate");
    self_shape(T_NOW, "270115080000Z", "the self-signed certificate is there");
    ok(cap_ident_self(NULL, 0, &n) == ESP_OK && n > 200 && n <= CAP_IDENT_SELF_MAX - 8, "its length, asked alone");
    ok(cap_ident_self(der, 100, &n) != ESP_OK, "a short buffer is refused");
    ok(cap_ident_state() == CAP_IDENT_KEY_MADE, "a self-signed certificate certifies nothing");
    signs = fake_ident_signs();
    ok(cap_ident_make() == ESP_OK && fake_ident_made() == 1 && fake_ident_signs() == signs,
       "a panel that has both makes nothing");
    fake_ident_pub_fails(ESP_ERR_INVALID_SIZE);
    ok(cap_ident_make() == ESP_ERR_INVALID_SIZE && fake_ident_made() == 1, "an unreadable key is reported, not replaced");
    fake_ident_pub_fails(ESP_OK);
    ok(cap_ident_reset() == ESP_OK && cap_ident_self(NULL, 0, &n) == ESP_ERR_NOT_FOUND, "reset takes it too");
    fake_captime_answers(2524608000 + 3661);
    ok(cap_ident_make() == ESP_OK, "a key made in 2050");
    self_shape(2524608000 + 3661, "20500101010101Z", "is valid from a GeneralizedTime, its serial padded");
    fake_ident_reset();
}

/* No time source: made without a clock, the certificate from the floor; nothing that needs time is allowed. */
static void test_without_clock(void)
{
    uint8_t csr[CAP_IDENT_CSR_MAX], cert[128] = {0x30};
    char id[CAP_IDENT_ID_LEN + 1], again[CAP_IDENT_ID_LEN + 1];
    size_t length = 0;

    fake_captime_waiting();
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    ok(cap_ident_make_without_clock() == ESP_ERR_INVALID_STATE && fake_ident_made() == 0, "no link: still no key");
    fake_tcp_set_up(ESP_OK);
    ok(cap_ident_make_without_clock() == ESP_OK && cap_ident_id(id) == ESP_OK, "a link and no clock: a key and an id");
    self_shape(TIME_FLOOR, "260101000000Z", "the certificate starts at the floor");
    ok(cap_ident_csr(csr, sizeof csr, &length) == ESP_ERR_INVALID_STATE, "no request without time");
    ok(cap_ident_cert_set(cert, sizeof cert) == ESP_ERR_INVALID_STATE, "no issued certificate without time");
    ok(cap_ident_make() == ESP_ERR_INVALID_STATE, "the clocked make still refuses");
    int signs = fake_ident_signs();
    fake_captime_answers(1700000000);
    ok(cap_ident_make_without_clock() == ESP_OK && fake_ident_signs() == signs, "a clock below the floor is not time");
    fake_captime_answers(T_NOW);
    ok(cap_ident_make() == ESP_OK && cap_ident_id(again) == ESP_OK && !strcmp(id, again) && fake_ident_made() == 1 &&
       fake_ident_signs() == signs, "time arriving later: the same key, id and certificate");
    self_shape(TIME_FLOOR, "260101000000Z", "the certificate still starts at the floor");
    fake_ident_reset();
    ok(cap_ident_make_without_clock() == ESP_OK, "with a clock it is the clocked make");
    self_shape(T_NOW, "270115080000Z", "the certificate starts at the time it was made");
    fake_ident_reset();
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

/* DEV-40: the one call that names a panel on the broker. */
static void test_mqtt_id(void)
{
    char id[CAP_IDENT_ID_LEN + 1] = "admin";

    fake_ident_reset();
    ok(cap_ident_mqtt_id("admin", id) == ESP_ERR_NOT_FOUND && !id[0], "without a key there is no broker name, never the account's");
    fake_ident_provision();
    ok(cap_ident_mqtt_id("admin", id) == ESP_OK && !strcmp(id, FAKE_IDENT_ID), "with a key it is the id, whatever account the panel logs in as");
    ok(cap_ident_mqtt_id(NULL, id) == ESP_OK && !strcmp(id, FAKE_IDENT_ID), "with or without an account");
    ok(cap_ident_mqtt_id(FAKE_IDENT_ID, id) == ESP_ERR_NOT_ALLOWED && !id[0], "an account named like the id is refused and leaves no name behind");
    fake_ident_reset();
}

int main(void)
{
    fake_reset_all();
    test_without_time();
    test_id();
    test_mqtt_id();
    test_taken();
    test_self();
    test_without_clock();
    test_request();
    test_certificate();
    test_hook();
    test_reset();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails != 0;
}
