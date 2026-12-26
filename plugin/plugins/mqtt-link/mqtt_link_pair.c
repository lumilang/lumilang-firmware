/* @req SEC-36. CPace-X25519-SHA512 over what the image links for TLS: PSA for X25519, SHA-512 and AES-GCM, mbedtls's
 * big numbers for the map onto the curve. */
#include "mqtt_link_pair.h"

#include <string.h>

#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include "mbedtls/private/bignum.h"
#include "psa/crypto.h"

#include "mqtt_link_join.h"

#define CURVE_A 486662
#define HASH_BLOCK 128

/* The draft's lv_cat: each part behind its length, which is one byte because no part here reaches 128. */
typedef struct {
    uint8_t bytes[400];
    size_t length;
    bool fits;
} text_t;

static void put(text_t *text, const void *part, size_t length)
{
    if (length > 127 || text->length + 1 + length > sizeof text->bytes) {
        text->fits = false;
        return;
    }
    text->bytes[text->length++] = (uint8_t) length;
    memcpy(text->bytes + text->length, part, length);
    text->length += length;
}

/* The hash of the text, which is wiped: it holds the code or the shared point. */
static bool hash(text_t *text, uint8_t out[PAIR_SECRET])
{
    size_t made = 0;
    bool good = text->fits && psa_crypto_init() == PSA_SUCCESS &&
                psa_hash_compute(PSA_ALG_SHA_512, text->bytes, text->length, out, PAIR_SECRET, &made) == PSA_SUCCESS;
    join_wipe(text, sizeof *text);
    return good;
}

/* Elligator 2: v = -A / (1 + 2 r^2), and -A - v where v^3 + A v^2 + v is no square; both are made whichever it is, since the
 * digest holds the code. */
enum { Q, R, V, W, E, NUMBERS };

/* v = -A / (1 + 2 r^2) mod q */
static bool curve_abscissa(mbedtls_mpi number[NUMBERS])
{
    mbedtls_mpi *q = &number[Q], *r = &number[R], *v = &number[V], *w = &number[W], *e = &number[E];
    return !(mbedtls_mpi_mul_mpi(w, r, r) || mbedtls_mpi_shift_l(w, 1) || mbedtls_mpi_add_int(w, w, 1) || mbedtls_mpi_mod_mpi(w, w, q) ||
             mbedtls_mpi_sub_int(e, q, 2) || mbedtls_mpi_exp_mod(v, w, e, q, NULL) || mbedtls_mpi_mul_int(v, v, CURVE_A) ||
             mbedtls_mpi_sub_mpi(v, q, v) || mbedtls_mpi_mod_mpi(v, v, q));
}

/* r = (v^3 + A v^2 + v) ^ ((q - 1) / 2) mod q: above 1 where v is no point's abscissa */
static bool curve_square(mbedtls_mpi number[NUMBERS])
{
    mbedtls_mpi *q = &number[Q], *r = &number[R], *v = &number[V], *w = &number[W], *e = &number[E];
    return !(mbedtls_mpi_add_int(w, v, CURVE_A) || mbedtls_mpi_mul_mpi(w, w, v) || mbedtls_mpi_add_int(w, w, 1) ||
             mbedtls_mpi_mul_mpi(w, w, v) || mbedtls_mpi_mod_mpi(w, w, q) || mbedtls_mpi_shift_r(e, 1) ||
             mbedtls_mpi_add_int(e, e, 1) || mbedtls_mpi_exp_mod(r, w, e, q, NULL));
}

static bool map_to_curve(uint8_t field[PAIR_SHARE])
{
    static const uint8_t PRIME[PAIR_SHARE] = {[0] = 0xed, [1 ... 30] = 0xff, [31] = 0x7f};
    mbedtls_mpi number[NUMBERS], *q = &number[Q], *v = &number[V], *w = &number[W];
    for (size_t index = 0; index < NUMBERS; index++) {
        mbedtls_mpi_init(&number[index]);
    }
    field[31] &= 0x7f;
    bool good = !mbedtls_mpi_read_binary_le(q, PRIME, sizeof PRIME) && !mbedtls_mpi_read_binary_le(&number[R], field, PAIR_SHARE) &&
                curve_abscissa(number) && curve_square(number);
    unsigned char no_square = mbedtls_mpi_cmp_int(&number[R], 1) > 0;
    good = good && !mbedtls_mpi_add_int(w, v, CURVE_A) && !mbedtls_mpi_sub_mpi(w, q, w) && !mbedtls_mpi_mod_mpi(w, w, q) &&
           !mbedtls_mpi_safe_cond_assign(v, w, no_square) && !mbedtls_mpi_write_binary_le(v, field, PAIR_SHARE);
    for (size_t index = 0; index < NUMBERS; index++) {
        mbedtls_mpi_free(&number[index]);   /* wipes it */
    }
    return good;
}

bool pair_generator(const uint8_t *password, size_t password_length, const uint8_t *context, size_t context_length,
                    const uint8_t *session, size_t session_length, uint8_t point[PAIR_SHARE])
{
    text_t text = {.fits = password_length <= HASH_BLOCK - 11};
    put(&text, "CPace255", 8);
    if (text.fits) {
        put(&text, password, password_length);
        text.bytes[text.length] = (uint8_t) (HASH_BLOCK - 1 - text.length);   /* zeros up to the hash's first block */
        text.length = HASH_BLOCK;
    }
    put(&text, context, context_length);
    put(&text, session, session_length);
    uint8_t digest[PAIR_SECRET];
    bool good = hash(&text, digest);
    memcpy(point, digest, PAIR_SHARE);
    join_wipe(digest, sizeof digest);
    return good && map_to_curve(point);
}

bool pair_multiply(const uint8_t scalar[PAIR_SHARE], const uint8_t point[PAIR_SHARE], uint8_t out[PAIR_SHARE])
{
    psa_key_id_t id;
    size_t made = 0;
    memset(out, 0, PAIR_SHARE);
    if (!join_key_import(PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY), PSA_ALG_ECDH, PSA_KEY_USAGE_DERIVE, scalar, PAIR_SHARE, &id)) {
        return false;
    }
    bool good = psa_raw_key_agreement(PSA_ALG_ECDH, id, point, PAIR_SHARE, out, PAIR_SHARE, &made) == PSA_SUCCESS;
    psa_destroy_key(id);
    uint8_t any = 0;
    for (size_t index = 0; index < PAIR_SHARE; index++) {
        any |= out[index];   /* all zero: the point was of low order, so the result tells nothing of the scalar */
    }
    return good && any;
}

bool pair_answer(const pair_exchange_t *exchange, pair_random_t random_fill, uint8_t share[PAIR_SHARE], uint8_t secret[PAIR_SECRET])
{
    uint8_t session[2 * PAIR_NONCE], scalar[PAIR_SHARE], point[PAIR_SHARE], shared[PAIR_SHARE];
    size_t panel_length = strlen(exchange->panel), server_length = strlen(exchange->server);
    memcpy(session, exchange->panel_nonce, PAIR_NONCE);
    memcpy(session + PAIR_NONCE, exchange->server_nonce, PAIR_NONCE);
    text_t text = {.fits = true};
    put(&text, "lumilang-pair-2", 15);
    put(&text, exchange->panel, panel_length);
    put(&text, exchange->server, server_length);
    random_fill(scalar, sizeof scalar);
    bool good = text.fits &&
                pair_generator((const uint8_t *) exchange->code, strlen(exchange->code), text.bytes, text.length, session, sizeof session, point) &&
                pair_multiply(scalar, exchange->server_share, shared) && pair_multiply(scalar, point, share);
    text = (text_t) {.fits = good};
    put(&text, "CPace255_ISK", 12);
    put(&text, session, sizeof session);
    put(&text, shared, sizeof shared);
    put(&text, exchange->server_share, PAIR_SHARE);
    put(&text, exchange->server, server_length);
    put(&text, share, PAIR_SHARE);
    put(&text, exchange->panel, panel_length);
    good = hash(&text, secret);
    join_wipe(scalar, sizeof scalar);
    join_wipe(shared, sizeof shared);
    join_wipe(point, sizeof point);
    return good;
}

/* The HMAC of `text` under the key `label` names. */
static bool tag_make(const uint8_t secret[PAIR_SECRET], const char *label, const void *text, size_t length, uint8_t tag[PAIR_TAG])
{
    uint8_t key[PAIR_TAG];
    bool good = join_mac(secret, PAIR_SECRET, label, strlen(label), key) && join_mac(key, sizeof key, text, length, tag);
    join_wipe(key, sizeof key);
    return good;
}

bool pair_open(const uint8_t secret[PAIR_SECRET], const uint8_t tag[PAIR_TAG], const uint8_t *sealed, size_t length, char *text, size_t room)
{
    static const uint8_t NONCE[12];   /* the key seals one message */
    uint8_t mine[PAIR_TAG], key[PAIR_TAG];
    psa_key_id_t id;
    size_t made = 0;
    text[0] = '\0';
    if (!tag_make(secret, "server-tag", sealed, length, mine) || !join_same(mine, tag) || !join_mac(secret, PAIR_SECRET, "login", 5, key)) {
        return false;
    }
    bool good = join_key_import(PSA_KEY_TYPE_AES, PSA_ALG_GCM, PSA_KEY_USAGE_DECRYPT, key, sizeof key, &id);
    join_wipe(key, sizeof key);
    if (good) {
        good = psa_aead_decrypt(id, PSA_ALG_GCM, NONCE, sizeof NONCE, NULL, 0, sealed, length, (uint8_t *) text, room - 1, &made) == PSA_SUCCESS;
        psa_destroy_key(id);
    }
    text[good ? made : 0] = '\0';
    return good;
}

bool pair_confirm(const uint8_t secret[PAIR_SECRET], uint8_t tag[PAIR_TAG])
{
    return tag_make(secret, "panel", "ok", 2, tag);
}

bool pair_key(const uint8_t secret[PAIR_SECRET], uint8_t key[PAIR_TAG])
{
    return join_mac(secret, PAIR_SECRET, "pairing", 7, key);
}
