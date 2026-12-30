/* @req SEC-29 */
#include "mcp_frame.h"

#include <stdio.h>
#include <string.h>

#include "cap_pair.h"
#include "hex_text.h"
#include "mbedtls/oid.h"
#include "mbedtls/x509_crt.h"
#include "mcp_values.h"
#include "psa/crypto.h"

#define ECDSA PSA_ALG_ECDSA(PSA_ALG_SHA_256)
#define P256_PAIR PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1)
#define P256_OPEN PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1)
#define ENDS_TEXT 176   /* a label, two ids, a session and a sequence with their line feeds */

static const char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

void mcp_text_of(const uint8_t *bytes, size_t length, char *out)
{
    uint32_t bits = 0;
    int held = 0;
    for (size_t at = 0; at < length; at++) {
        bits = bits << 8 | bytes[at];
        for (held += 8; held >= 6; held -= 6) {
            *out++ = DIGITS[bits >> (held - 6) & 63];
        }
    }
    if (held) {
        *out++ = DIGITS[bits << (6 - held) & 63];
    }
    *out = '\0';
}

size_t mcp_bytes_any(const char *text, size_t length, uint8_t *out, size_t room)
{
    uint32_t bits = 0;
    int held = 0;
    size_t made = 0;
    for (size_t at = 0; at < length; at++) {
        const char *digit = text[at] ? strchr(DIGITS, text[at]) : NULL;
        if (!digit) {
            return 0;
        }
        bits = bits << 6 | (uint32_t) (digit - DIGITS);
        held += 6;
        if (held >= 8) {
            held -= 8;
            if (made == room) {
                return 0;
            }
            out[made++] = (uint8_t) (bits >> held);
        }
    }
    return held < 6 && !(bits & ((1u << held) - 1)) ? made : 0;   /* one text per value: no spare bits */
}

bool mcp_bytes_of(const char *text, size_t length, uint8_t *out, size_t want)
{
    return mcp_bytes_any(text, length, out, want) == want;
}

/* --- the panel's key */

bool mcp_key_make(mcp_key_t *key)
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t id;
    size_t made;
    psa_set_key_type(&attributes, P256_PAIR);
    psa_set_key_bits(&attributes, 256);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_EXPORT | PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&attributes, ECDSA);
    if (psa_crypto_init() != PSA_SUCCESS || psa_generate_key(&attributes, &id) != PSA_SUCCESS) {
        return false;
    }
    bool good = psa_export_key(id, key->secret, sizeof key->secret, &made) == PSA_SUCCESS &&
                psa_export_public_key(id, key->open, sizeof key->open, &made) == PSA_SUCCESS && made == sizeof key->open;
    psa_destroy_key(id);
    return good;
}

static const uint8_t SPKI_HEAD[26] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01,
                                      0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00};
#define SPKI (sizeof SPKI_HEAD + MCP_OPEN)

bool mcp_key_id(const uint8_t open[MCP_OPEN], char id[MCP_ID])
{
    uint8_t spki[SPKI], hash[32];
    memcpy(spki, SPKI_HEAD, sizeof SPKI_HEAD);
    memcpy(spki + sizeof SPKI_HEAD, open, MCP_OPEN);
    bool good = join_sha256(spki, sizeof spki, hash);
    hex_encode(hash, good ? (MCP_ID - 1) / 2 : 0, id);
    return good;
}

bool mcp_key_good(const uint8_t open[MCP_OPEN])
{
    psa_key_id_t id;
    bool good = join_key_import(P256_OPEN, ECDSA, PSA_KEY_USAGE_VERIFY_HASH, open, MCP_OPEN, &id);
    if (good) {
        psa_destroy_key(id);
    }
    return good;
}

static bool sign_hash(const mcp_key_t *key, const uint8_t hash[32], uint8_t signature[64])
{
    psa_key_id_t id;
    size_t made = 0;
    if (!join_key_import(P256_PAIR, ECDSA, PSA_KEY_USAGE_SIGN_HASH, key->secret, sizeof key->secret, &id)) {
        return false;
    }
    bool good = psa_sign_hash(id, ECDSA, hash, 32, signature, 64, &made) == PSA_SUCCESS;
    psa_destroy_key(id);
    return good;
}

static bool verify_hash(const uint8_t open[MCP_OPEN], const uint8_t hash[32], const char *signature, size_t length)
{
    uint8_t raw[64];
    psa_key_id_t id;
    if (!mcp_bytes_of(signature, length, raw, sizeof raw) ||
        !join_key_import(P256_OPEN, ECDSA, PSA_KEY_USAGE_VERIFY_HASH, open, MCP_OPEN, &id)) {
        return false;
    }
    bool good = psa_verify_hash(id, ECDSA, hash, 32, raw, sizeof raw) == PSA_SUCCESS;
    psa_destroy_key(id);
    return good;
}

bool mcp_sign(const mcp_key_t *key, const void *text, size_t length, char signature[MCP_SIGNATURE_TEXT])
{
    uint8_t hash[32], raw[64];
    bool good = join_sha256(text, length, hash) && sign_hash(key, hash, raw);
    mcp_text_of(raw, good ? sizeof raw : 0, signature);
    return good;
}

bool mcp_verify(const uint8_t open[MCP_OPEN], const void *text, size_t length, const char *signature, size_t signature_length)
{
    uint8_t hash[32];
    return join_sha256(text, length, hash) && verify_hash(open, hash, signature, signature_length);
}

/* One half of a signature as a DER INTEGER: no leading zero but the one that keeps it positive. */
static size_t integer_put(uint8_t *out, const uint8_t half[32])
{
    size_t from = 0;
    while (from < 31 && !half[from]) {
        from++;
    }
    size_t pad = half[from] >> 7, length = 32 - from + pad;
    out[0] = 0x02;
    out[1] = (uint8_t) length;
    out[2] = 0;
    memcpy(out + 2 + pad, half + from, 32 - from);
    return 2 + length;
}

size_t mcp_request(const mcp_key_t *key, uint8_t out[MCP_REQUEST_MAX])
{
    /* version 0, an empty subject, the key, no attributes: 100 bytes whatever the key */
    static const uint8_t HEAD[] = {0x30, 0x62, 0x02, 0x01, 0x00, 0x30, 0x00}, ATTRIBUTES[] = {0xa0, 0x00};
    static const uint8_t ALGORITHM[] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};
    enum { INFO = sizeof HEAD + SPKI + sizeof ATTRIBUTES };
    _Static_assert(INFO == 100, "HEAD names 98 bytes of content");
    uint8_t info[INFO], hash[32], raw[64], pair[72], *end = out + 3;
    memcpy(info, HEAD, sizeof HEAD);
    memcpy(info + sizeof HEAD, SPKI_HEAD, sizeof SPKI_HEAD);
    memcpy(info + sizeof HEAD + sizeof SPKI_HEAD, key->open, MCP_OPEN);
    memcpy(info + INFO - sizeof ATTRIBUTES, ATTRIBUTES, sizeof ATTRIBUTES);
    if (!join_sha256(info, sizeof info, hash) || !sign_hash(key, hash, raw)) {
        return 0;
    }
    size_t numbers = integer_put(pair, raw);
    numbers += integer_put(pair + numbers, raw + 32);
    memcpy(end, info, sizeof info);
    end += sizeof info;
    memcpy(end, ALGORITHM, sizeof ALGORITHM);
    end += sizeof ALGORITHM;
    const uint8_t BITS[] = {0x03, (uint8_t) (numbers + 3), 0x00, 0x30, (uint8_t) numbers};
    memcpy(end, BITS, sizeof BITS);
    memcpy(end + sizeof BITS, pair, numbers);
    end += sizeof BITS + numbers;
    size_t length = (size_t) (end - out) - 3;   /* 175 to 185: always the two-byte form */
    out[0] = 0x30;
    out[1] = 0x81;
    out[2] = (uint8_t) length;
    return length + 3;
}

void mcp_key_der(const mcp_key_t *key, uint8_t out[MCP_KEY_DER])
{
    static const uint8_t HEAD[] = {0x30, 0x77, 0x02, 0x01, 0x01, 0x04, 0x20};
    static const uint8_t CURVE[] = {0xa0, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0xa1, 0x44, 0x03, 0x42, 0x00};
    _Static_assert(sizeof HEAD + 32 + sizeof CURVE + MCP_OPEN == MCP_KEY_DER, "the four parts fill it");
    memcpy(out, HEAD, sizeof HEAD);
    memcpy(out + sizeof HEAD, key->secret, 32);
    memcpy(out + sizeof HEAD + 32, CURVE, sizeof CURVE);
    memcpy(out + sizeof HEAD + 32 + sizeof CURVE, key->open, MCP_OPEN);
}

/* Days since 1970 of a date (Howard Hinnant's days_from_civil): timegm() is no part of newlib. */
static int64_t day_number(int year, int month, int day)
{
    year -= month <= 2;
    int64_t era = year / 400;
    int64_t year_of_era = year - era * 400;
    int64_t day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return era * 146097 + year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year - 719468;
}

static uint64_t seconds_of(const mbedtls_x509_time *when)
{
    int64_t days = day_number(when->year, when->mon, when->day);
    return days < 0 ? 0 : (uint64_t) days * 86400 + (uint64_t) (when->hour * 3600 + when->min * 60 + when->sec);
}

/* The subject is one common name, the panel's id. */
static bool subject_named(const mbedtls_x509_name *name, const char *id)
{
    return name->oid.p && !name->next && !MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) && name->val.len == MCP_ID - 1 && !memcmp(name->val.p, id, MCP_ID - 1);
}

static bool for_clients_only(const mbedtls_x509_crt *certificate)
{
    const mbedtls_x509_sequence *use = &certificate->ext_key_usage;
    return use->buf.p && !use->next && !MBEDTLS_OID_CMP(MBEDTLS_OID_CLIENT_AUTH, &use->buf);
}

bool mcp_certificate_good(const uint8_t *der, size_t length, const uint8_t open[MCP_OPEN], uint64_t now)
{
    char id[MCP_ID];
    mbedtls_x509_crt certificate;
    mbedtls_x509_crt_init(&certificate);
    bool good = mcp_key_id(open, id) && !mbedtls_x509_crt_parse_der(&certificate, der, length) && certificate.raw.len == length &&
                subject_named(&certificate.subject, id) && for_clients_only(&certificate) &&
                certificate.pk_raw.len == SPKI && !memcmp(certificate.pk_raw.p, SPKI_HEAD, sizeof SPKI_HEAD) &&
                !memcmp(certificate.pk_raw.p + sizeof SPKI_HEAD, open, MCP_OPEN) &&
                seconds_of(&certificate.valid_from) <= now && now <= seconds_of(&certificate.valid_to);
    mbedtls_x509_crt_free(&certificate);
    return good;
}

uint64_t mcp_certificate_from(const uint8_t *der, size_t length)
{
    mbedtls_x509_crt certificate;
    mbedtls_x509_crt_init(&certificate);
    uint64_t from = mbedtls_x509_crt_parse_der(&certificate, der, length) ? 0 : seconds_of(&certificate.valid_from);
    mbedtls_x509_crt_free(&certificate);
    return from;
}

size_t mcp_certificate_der(const char *pem, uint8_t *out, size_t room)
{
    mbedtls_x509_crt certificate;
    mbedtls_x509_crt_init(&certificate);
    size_t length = mbedtls_x509_crt_parse(&certificate, (const uint8_t *) pem, strlen(pem) + 1) || certificate.raw.len > room ? 0 : certificate.raw.len;
    if (length) {
        memcpy(out, certificate.raw.p, length);
    }
    mbedtls_x509_crt_free(&certificate);
    return length;
}

/* --- pairing */

bool mcp_tag(const uint8_t secret[64], const char *label, const void *text, size_t length, char tag[65])
{
    uint8_t key[32], made[32];
    bool good = join_mac(secret, 64, label, strlen(label), key) && join_mac(key, sizeof key, text, length, made);
    join_wipe(key, sizeof key);
    hex_encode(made, good ? sizeof made : 0, tag);
    return good;
}

bool mcp_pairing_id(const uint8_t secret[64], char id[MCP_ID])
{
    uint8_t made[32];
    bool good = join_mac(secret, 64, "mcp-pairing", 11, made);
    hex_encode(made, good ? (MCP_ID - 1) / 2 : 0, id);
    return good;
}

/* --- frames */

/* The text a signature covers, hashed in two pieces, so a large screen is not copied. */
static bool frame_hash(bool up, const mcp_ends_t *ends, const char *rest, size_t length, uint8_t hash[32])
{
    char head[ENDS_TEXT];
    int size = snprintf(head, sizeof head, "lumilang-mcp-frame-1\n%s\n%s\n%s\n%s\n", up ? "up" : "dn", ends->panel, ends->pairing,
                        ends->session[0] ? ends->session : "-");
    psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
    size_t made;
    bool good = size > 0 && (size_t) size < sizeof head && psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&operation, PSA_ALG_SHA_256) == PSA_SUCCESS &&
                psa_hash_update(&operation, (const uint8_t *) head, (size_t) size) == PSA_SUCCESS &&
                psa_hash_update(&operation, (const uint8_t *) rest, length) == PSA_SUCCESS && psa_hash_finish(&operation, hash, 32, &made) == PSA_SUCCESS;
    psa_hash_abort(&operation);
    return good;
}

/* A decimal without a leading zero, ended by '.', and what follows it; NULL when it is none. */
static const char *number_read(const char *at, const char *end, uint64_t most, uint64_t *out)
{
    const char *start = at;
    uint64_t value = 0;
    while (at < end && *at >= '0' && *at <= '9') {
        value = value * 10 + (uint64_t) (*at++ - '0');
        if (value > most) {
            return NULL;
        }
    }
    *out = value;
    return at > start && at < end && *at == '.' && (*start != '0' || at == start + 1) ? at + 1 : NULL;
}

typedef struct {
    uint64_t sequence, expiry;
    char kind[MCP_KIND];
    const char *payload;
} head_t;

#define SIGNED_FROM MCP_SIGNATURE_TEXT   /* the signature's 86 characters and the dot */
#define EXPIRY_MOST 9999999999999999ULL

static bool head_read(const char *bytes, size_t length, head_t *head)
{
    const char *end = bytes + length, *at = bytes + SIGNED_FROM;
    if (length <= SIGNED_FROM || bytes[SIGNED_FROM - 1] != '.' || !(at = number_read(at, end, UINT32_MAX, &head->sequence)) ||
        !(at = number_read(at, end, EXPIRY_MOST, &head->expiry))) {
        return false;
    }
    size_t count = 0;
    while (at + count < end && count < MCP_KIND - 1 && ((at[count] >= 'a' && at[count] <= 'z') || at[count] == '-')) {
        count++;
    }
    if (!count || at + count == end || at[count] != '.') {
        return false;
    }
    memcpy(head->kind, at, count);
    head->kind[count] = '\0';
    head->payload = at + count + 1;
    return true;
}

static bool kind_alone(bool up, const char *kind)
{
    return up ? !strcmp(kind, "hello") || !strcmp(kind, "release") : !strcmp(kind, "welcome") || !strcmp(kind, "no") || !strcmp(kind, "call");
}

bool mcp_frame_alone(bool up, const char *bytes, size_t length)
{
    head_t head;
    return head_read(bytes, length, &head) && kind_alone(up, head.kind);
}

bool mcp_frame_take(const uint8_t open[MCP_OPEN], bool up, const mcp_ends_t *ends, uint32_t last, uint64_t now, const char *bytes, size_t length,
                    mcp_frame_t *frame)
{
    uint8_t hash[32];
    head_t head;
    if (!head_read(bytes, length, &head) || !frame_hash(up, ends, bytes + SIGNED_FROM, length - SIGNED_FROM, hash) ||
        !verify_hash(open, hash, bytes, SIGNED_FROM - 1)) {
        return false;
    }
    bool alone = !ends->session[0];
    uint64_t ahead = !strcmp(head.kind, "release") ? MCP_RELEASE_EXPIRY_S : MCP_FRAME_EXPIRY_MAX_S;
    if (kind_alone(up, head.kind) != alone || (alone ? head.sequence != 0 : head.sequence <= last) ||
        head.expiry + (up ? MCP_CLOCK_TOLERANCE_S : 0) < now || head.expiry > now + ahead + MCP_CLOCK_TOLERANCE_S) {
        return false;
    }
    frame->sequence = (uint32_t) head.sequence;
    memcpy(frame->kind, head.kind, sizeof frame->kind);
    frame->payload = head.payload;
    frame->length = (size_t) (bytes + length - head.payload);
    return true;
}

size_t mcp_frame_make(const mcp_key_t *key, bool up, const mcp_ends_t *ends, uint32_t sequence, uint64_t expiry, const char *kind,
                      const char *payload, char *out, size_t room)
{
    uint8_t hash[32], raw[64];
    if (room <= SIGNED_FROM) {
        return 0;
    }
    int size = snprintf(out + SIGNED_FROM, room - SIGNED_FROM, "%u.%llu.%s.%s", (unsigned) sequence, (unsigned long long) expiry, kind, payload);
    if (size < 0 || (size_t) size >= room - SIGNED_FROM || !frame_hash(up, ends, out + SIGNED_FROM, (size_t) size, hash) || !sign_hash(key, hash, raw)) {
        return 0;
    }
    mcp_text_of(raw, sizeof raw, out);
    out[SIGNED_FROM - 1] = '.';
    return SIGNED_FROM + (size_t) size;
}

bool mcp_session_id(const uint8_t hello[32], const void *welcome, size_t length, char session[MCP_SESSION])
{
    static const char LABEL[] = "lumilang-mcp-session-1\n";
    uint8_t text[sizeof LABEL - 1 + 64], hash[32];
    memcpy(text, LABEL, sizeof LABEL - 1);
    memcpy(text + sizeof LABEL - 1, hello, 32);
    bool good = join_sha256(welcome, length, text + sizeof LABEL - 1 + 32) && join_sha256(text, sizeof text, hash);
    hex_encode(hash, good ? sizeof hash : 0, session);
    return good;
}

/* HKDF for one block (RFC 5869): extract is HMAC(salt, shared), expand is HMAC(that, label || 1). */
bool mcp_up_key(const mcp_key_t *once, const uint8_t open[MCP_OPEN], const char *session, uint8_t key[32])
{
    static const char LABEL[] = "lumilang-mcp-up-1\x01";
    uint8_t shared[32], salt[32], extracted[32];
    psa_key_id_t id;
    size_t made = 0;
    if (!hex_decode_lowercase(session, strlen(session), salt, sizeof salt) ||
        !join_key_import(P256_PAIR, PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE, once->secret, sizeof once->secret, &id)) {
        return false;
    }
    bool good = psa_raw_key_agreement(PSA_ALG_ECDH, id, open, MCP_OPEN, shared, sizeof shared, &made) == PSA_SUCCESS;
    psa_destroy_key(id);
    good = good && join_mac(salt, sizeof salt, shared, sizeof shared, extracted) && join_mac(extracted, sizeof extracted, LABEL, sizeof LABEL - 1, key);
    join_wipe(shared, sizeof shared);
    join_wipe(extracted, sizeof extracted);
    return good;
}

size_t mcp_seal(const uint8_t key[32], const mcp_ends_t *ends, uint32_t sequence, const char *frame, size_t length, uint8_t *out, size_t room)
{
    char bound[ENDS_TEXT];
    uint8_t nonce[12] = {[8] = (uint8_t) (sequence >> 24), [9] = (uint8_t) (sequence >> 16), [10] = (uint8_t) (sequence >> 8), [11] = (uint8_t) sequence};
    int size = snprintf(bound, sizeof bound, "lumilang-mcp-up-1\n%s\n%s\n%s\n%u", ends->panel, ends->pairing, ends->session, (unsigned) sequence);
    int head = snprintf((char *) out, room, "e.%u.", (unsigned) sequence);
    psa_key_id_t id;
    size_t made = 0;
    if (size < 0 || (size_t) size >= sizeof bound || head < 0 || (size_t) head >= room ||
        !join_key_import(PSA_KEY_TYPE_AES, PSA_ALG_GCM, PSA_KEY_USAGE_ENCRYPT, key, 32, &id)) {
        return 0;
    }
    bool good = psa_aead_encrypt(id, PSA_ALG_GCM, nonce, sizeof nonce, (const uint8_t *) bound, (size_t) size, (const uint8_t *) frame, length,
                                 out + head, room - (size_t) head, &made) == PSA_SUCCESS;
    psa_destroy_key(id);
    return good ? (size_t) head + made : 0;
}
