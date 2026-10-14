/* @req OTA-11
 * @req OTA-13
 */
#include "chainload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char) (c | 0x20);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

static bool unhex(const char *t, size_t n, uint8_t out[32])
{
    for (size_t i = 0; n == 64 && i < 32; i++) {
        int hi = nibble(t[2 * i]), lo = nibble(t[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t) (hi << 4 | lo);
    }
    return n == 64;
}

void chain_hex(const uint8_t sha[32], char out[65])
{
    for (int i = 0; i < 32; i++) {
        snprintf(out + 2 * i, 3, "%02x", sha[i]);
    }
}

static bool num(const char *v, size_t n, uint32_t *out)
{
    if (n == 0 || n > 10) {
        return false;
    }
    uint64_t x = 0;
    for (size_t i = 0; i < n; i++) {
        if (v[i] < '0' || v[i] > '9') {
            return false;
        }
        x = x * 10 + (uint64_t) (v[i] - '0');
    }
    if (x > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t) x;
    return true;
}

static bool copy(char *dst, size_t cap, const char *v, size_t n)
{
    if (n == 0 || n >= cap) {
        return false;
    }
    memcpy(dst, v, n);
    dst[n] = '\0';
    return true;
}

#define REFUSE(...) do { snprintf(why, whyn, __VA_ARGS__); return false; } while (0)

typedef bool (*field_fn)(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn);

static bool f_src(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (n == 3 && !memcmp(v, "url", 3)) {
        o->src = CHAIN_SRC_URL;
        return true;
    }
    if (n == 5 && !memcmp(v, "topic", 5)) {
#if CHAIN_HAS_TOPIC
        o->src = CHAIN_SRC_TOPIC;
        return true;
#else
        REFUSE("this is a release build: it fetches only from an https url, never from a broker topic");
#endif
    }
    REFUSE("src is url or topic");
}

static bool f_url(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!copy(o->url, sizeof(o->url), v, n)) {
        REFUSE("url is empty or longer than %d", CHAIN_URL_MAX - 1);
    }
    return true;
}

static bool f_size(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!num(v, n, &o->size) || o->size == 0) {
        REFUSE("size is a positive byte count");
    }
    return true;
}

static bool f_sha(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!unhex(v, n, o->sha)) {
        REFUSE("sha256 is 64 hex characters");
    }
    o->has_sha = true;
    return true;
}

static bool f_version(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!copy(o->version, sizeof(o->version), v, n)) {
        REFUSE("version is 1 to %d characters", CHAIN_VER_MAX - 1);
    }
    return true;
}

static bool f_chunk(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!num(v, n, &o->chunk) || o->chunk < CHAIN_CHUNK_MIN || o->chunk > CHAIN_CHUNK_MAX) {
        REFUSE("chunk is %d..%d bytes", CHAIN_CHUNK_MIN, CHAIN_CHUNK_MAX);
    }
    return true;
}

static bool f_board(chain_order_t *o, const char *v, size_t n, char *why, size_t whyn)
{
    if (!copy(o->board, sizeof(o->board), v, n)) {
        REFUSE("board is 1 to %d characters", CHAIN_ID_MAX - 1);
    }
    return true;
}

static const struct { const char *key; field_fn fn; } FIELDS[] = {
    {"src", f_src}, {"url", f_url}, {"size", f_size}, {"sha256", f_sha},
    {"version", f_version}, {"chunk", f_chunk}, {"board", f_board},
};

static bool field(chain_order_t *o, const char *k, size_t kn, const char *v, size_t vn, char *why, size_t whyn)
{
    for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
        if (strlen(FIELDS[i].key) == kn && !memcmp(FIELDS[i].key, k, kn)) {
            return FIELDS[i].fn(o, v, vn, why, whyn);
        }
    }
    REFUSE("unknown key '%.*s'", (int) kn, k);
}

/* Whether the fields together make an order one source can carry out. */
static bool complete(const chain_order_t *o, char *why, size_t whyn)
{
    if (!o->version[0]) {
        REFUSE("an order names the version it installs: the image is held to it, and an older one is refused");
    }
    if (o->src == CHAIN_SRC_URL) {
        if (!o->url[0] || o->chunk) {
            REFUSE("src=url needs url= and takes no chunk=");
        }
        return true;
    }
    if (o->src == CHAIN_SRC_TOPIC) {
        if (o->url[0] || !o->size || !o->has_sha || !o->chunk) {
            REFUSE("src=topic needs size, sha256 and chunk, and takes no url: nothing else says when the image is whole");
        }
        return true;
    }
    REFUSE("no src: src=url url=https://...");
}

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool chain_order_parse(const char *text, chain_order_t *o, char *why, size_t whyn)
{
    memset(o, 0, sizeof(*o));
    if (why && whyn) {
        why[0] = '\0';
    }
    if (!text || strlen(text) >= CHAIN_TEXT_MAX) {
        REFUSE("an order is at most %d characters", CHAIN_TEXT_MAX - 1);
    }
    for (const char *p = text; *p;) {
        while (space(*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *eq = p;
        while (*eq && *eq != '=' && !space(*eq)) {
            eq++;
        }
        if (*eq != '=') {
            REFUSE("'%.*s' is not key=value", (int) (eq - p), p);
        }
        const char *end = eq + 1;
        while (*end && !space(*end)) {
            end++;
        }
        if (!field(o, p, (size_t) (eq - p), eq + 1, (size_t) (end - eq - 1), why, whyn)) {
            return false;
        }
        p = end;
    }
    return complete(o, why, whyn);
}

bool chain_order_format(const chain_order_t *o, char *out, size_t n)
{
    if (o->src != CHAIN_SRC_URL && o->src != CHAIN_SRC_TOPIC) {
        return false;
    }
    char head[CHAIN_URL_MAX + 16], size[24] = "", sha[80] = "", ver[CHAIN_VER_MAX + 16] = "";
    if (o->src == CHAIN_SRC_URL) {
        snprintf(head, sizeof(head), "src=url url=%s", o->url);
    } else {
        snprintf(head, sizeof(head), "src=topic chunk=%u", (unsigned) o->chunk);
    }
    if (o->size) {
        snprintf(size, sizeof(size), " size=%u", (unsigned) o->size);
    }
    if (o->has_sha) {
        char hex[65];
        chain_hex(o->sha, hex);
        snprintf(sha, sizeof(sha), " sha256=%s", hex);
    }
    if (o->version[0]) {
        snprintf(ver, sizeof(ver), " version=%s", o->version);
    }
    char board[CHAIN_ID_MAX + 8] = "";
    if (o->board[0]) {
        snprintf(board, sizeof(board), " board=%s", o->board);
    }
    int w = snprintf(out, n, "%s%s%s%s%s", head, size, sha, ver, board);
    return w > 0 && (size_t) w < n;
}

bool chain_order_same(const chain_order_t *a, const chain_order_t *b)
{
    return !memcmp(a, b, sizeof(*a));   /* parse zeroes the struct first, so padding compares equal */
}

#if CHAIN_HAS_TOPIC
uint32_t chain_order_chunks(const chain_order_t *o)
{
    return o->chunk ? (o->size + o->chunk - 1) / o->chunk : 0;
}

bool chain_chunk_topic(const char *id, uint32_t seq, char *out, size_t n)
{
    int w = snprintf(out, n, "disp/%s/dn/fw/%u", id, (unsigned) seq);
    return w > 0 && (size_t) w < n;
}
#endif
