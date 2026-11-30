/* Base64 and SHA-256 for the dev session's wire and an app's Basic credentials: the image's mbedtls and PSA on a board,
 * written out on the host so a host test needs no crypto library. @req DEV-49 @req PLG-124 */
#include <string.h>

#include "python_dev.h"

#ifdef ESP_PLATFORM
#include "mbedtls/base64.h"
#include "psa/crypto.h"

size_t python_dev_base64_encode(const uint8_t *in, size_t length, char *out, size_t room)
{
    size_t written = 0;
    if (room) out[0] = '\0';   /* mbedtls writes nothing for no bytes */
    return mbedtls_base64_encode((unsigned char *) out, room, &written, in, length) ? 0 : written;
}

/* As strict as the host's, but mbedtls skips whitespace, which a chunk (one sscanf word) never holds. */
long python_dev_base64_decode(const char *in, uint8_t *out, size_t room)
{
    size_t written = 0;
    return mbedtls_base64_decode(out, room, &written, (const unsigned char *) in, strlen(in)) ? -1 : (long) written;
}

/* The image's own SHA-256 (PSA, hardware where the chip has it); psa_crypto_init() runs at boot. */
void python_dev_sha256(const void *data, size_t length, uint8_t digest[32])
{
    size_t written = 0;
    if (psa_hash_compute(PSA_ALG_SHA_256, data, length, digest, 32, &written) != PSA_SUCCESS || written != 32)
        memset(digest, 0, 32);   /* matches no grant: a failed hash opens nothing */
}
#else
static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t python_dev_base64_encode(const uint8_t *in, size_t length, char *out, size_t room)
{
    size_t need = (length + 2) / 3 * 4;
    if (need + 1 > room) return 0;
    size_t at = 0;
    for (size_t index = 0; index < length; index += 3) {
        uint32_t word = (uint32_t) in[index] << 16;
        if (index + 1 < length) word |= (uint32_t) in[index + 1] << 8;
        if (index + 2 < length) word |= in[index + 2];
        out[at++] = ALPHABET[(word >> 18) & 63];
        out[at++] = ALPHABET[(word >> 12) & 63];
        out[at++] = index + 1 < length ? ALPHABET[(word >> 6) & 63] : '=';
        out[at++] = index + 2 < length ? ALPHABET[word & 63] : '=';
    }
    out[at] = '\0';
    return at;
}

static int sextet(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* Strict: a length that is a multiple of 4, padding only at the end; anything else is refused, never guessed at. */
long python_dev_base64_decode(const char *in, uint8_t *out, size_t room)
{
    size_t length = strlen(in);
    if (length % 4) return -1;
    size_t at = 0;
    for (size_t index = 0; index < length; index += 4) {
        int value[4];
        int pad = 0;
        for (int part = 0; part < 4; part++) {
            char c = in[index + part];
            if (c == '=' && index + 4 == length && part >= 2) {
                value[part] = 0;
                pad++;
            } else if (pad || (value[part] = sextet(c)) < 0) {
                return -1;
            }
        }
        uint32_t word = (uint32_t) value[0] << 18 | (uint32_t) value[1] << 12 | (uint32_t) value[2] << 6 | (uint32_t) value[3];
        size_t bytes = 3u - (size_t) pad;
        if (at + bytes > room) return -1;
        out[at++] = (uint8_t) (word >> 16);
        if (bytes > 1) out[at++] = (uint8_t) (word >> 8);
        if (bytes > 2) out[at++] = (uint8_t) word;
    }
    return (long) at;
}

typedef struct { uint32_t state[8]; uint64_t bytes; uint8_t block[64]; size_t used; } sha256_t;

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotate(uint32_t value, unsigned by) { return value >> by | value << (32 - by); }

static void compress(sha256_t *hash, const uint8_t *block)
{
    uint32_t w[64], s[8];
    for (int index = 0; index < 16; index++)
        w[index] = (uint32_t) block[index * 4] << 24 | (uint32_t) block[index * 4 + 1] << 16 |
                   (uint32_t) block[index * 4 + 2] << 8 | block[index * 4 + 3];
    for (int index = 16; index < 64; index++) {
        uint32_t s0 = rotate(w[index - 15], 7) ^ rotate(w[index - 15], 18) ^ (w[index - 15] >> 3);
        uint32_t s1 = rotate(w[index - 2], 17) ^ rotate(w[index - 2], 19) ^ (w[index - 2] >> 10);
        w[index] = w[index - 16] + s0 + w[index - 7] + s1;
    }
    memcpy(s, hash->state, sizeof s);
    for (int index = 0; index < 64; index++) {
        uint32_t t1 = s[7] + (rotate(s[4], 6) ^ rotate(s[4], 11) ^ rotate(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[index] + w[index];
        uint32_t t2 = (rotate(s[0], 2) ^ rotate(s[0], 13) ^ rotate(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 7 * sizeof s[0]);
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (int index = 0; index < 8; index++) hash->state[index] += s[index];
}

static void sha256_add(sha256_t *hash, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    hash->bytes += length;
    while (length) {
        size_t take = 64 - hash->used < length ? 64 - hash->used : length;
        memcpy(hash->block + hash->used, bytes, take);
        hash->used += take;
        bytes += take;
        length -= take;
        if (hash->used == 64) {
            compress(hash, hash->block);
            hash->used = 0;
        }
    }
}

void python_dev_sha256(const void *data, size_t length, uint8_t digest[32])
{
    sha256_t hash = { .state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19} };
    sha256_add(&hash, data, length);
    uint64_t bits = hash.bytes * 8;
    uint8_t pad = 0x80, zero = 0, size[8];
    sha256_add(&hash, &pad, 1);
    while (hash.used != 56) sha256_add(&hash, &zero, 1);
    for (int index = 0; index < 8; index++) size[index] = (uint8_t) (bits >> (56 - 8 * index));
    sha256_add(&hash, size, 8);
    for (int index = 0; index < 8; index++)
        for (int part = 0; part < 4; part++) digest[index * 4 + part] = (uint8_t) (hash.state[index] >> (24 - 8 * part));
}
#endif
