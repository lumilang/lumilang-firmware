/* @req SEC-45. X25519, AES-256-GCM, SHA-256 and HMAC are PSA's, reached as mqtt-link's code exchange reaches them. */
#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json_stream.h"
#include "mqtt_link_join.h"
#include "mqtt_link_pair.h"
#include "psa/crypto.h"

enum { TAG = 16, HEAD = 10, PROLOGUE_ROOM = 256, TOLERANCE = 30, EXPIRY_ROOM = 300 };   /* clock_tolerance_s, frame_expiry_max_s */

/* What an exchange computes with, on the stack until it verified. */
typedef struct {
    uint8_t chain[SESSION_KEY], hash[SESSION_KEY], key[SESSION_KEY];
} state_t;

static bool mix_hash(state_t *state, const void *data, size_t length)
{
    uint8_t text[SESSION_KEY + PROLOGUE_ROOM];
    if (length > PROLOGUE_ROOM) return false;
    memcpy(text, state->hash, SESSION_KEY);
    memcpy(text + SESSION_KEY, data, length);
    return join_sha256(text, SESSION_KEY + length, state->hash);
}

/* HKDF() with two outputs, as Noise's section 4.3 spells it. */
static bool derive(const uint8_t chain[SESSION_KEY], const uint8_t *material, size_t length, uint8_t first[SESSION_KEY], uint8_t second[SESSION_KEY])
{
    uint8_t key[SESSION_KEY], text[SESSION_KEY + 1] = {1};
    bool good = join_mac(chain, SESSION_KEY, material, length, key) && join_mac(key, sizeof key, text, 1, first);
    memcpy(text, first, SESSION_KEY);
    text[SESSION_KEY] = 2;
    good = good && join_mac(key, sizeof key, text, sizeof text, second);
    join_wipe(key, sizeof key);
    join_wipe(text, sizeof text);
    return good;
}

static bool mix_key(state_t *state, const uint8_t secret[SESSION_KEY], const uint8_t public[SESSION_KEY])
{
    uint8_t shared[SESSION_KEY], chain[SESSION_KEY];
    bool good = pair_multiply(secret, public, shared) && derive(state->chain, shared, sizeof shared, chain, state->key);
    if (good) memcpy(state->chain, chain, sizeof chain);
    join_wipe(shared, sizeof shared);
    join_wipe(chain, sizeof chain);
    return good;
}

/* AES-256-GCM with Noise's nonce: 4 zero bytes, then `n` with its highest byte first. `room` is of `out`; the length made, or -1. */
static int crypt(bool seal, const uint8_t key[SESSION_KEY], uint64_t n, const uint8_t *more, size_t more_length, const void *in, size_t length, uint8_t *out, size_t room)
{
    uint8_t nonce[12] = {0};
    psa_key_id_t id;
    size_t made = 0;
    for (int index = 11; n; n >>= 8) nonce[index--] = (uint8_t) n;
    if (!join_key_import(PSA_KEY_TYPE_AES, PSA_ALG_GCM, seal ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT, key, SESSION_KEY, &id)) return -1;
    psa_status_t status = (seal ? psa_aead_encrypt : psa_aead_decrypt)(id, PSA_ALG_GCM, nonce, sizeof nonce, more, more_length, in, length, out, room, &made);
    psa_destroy_key(id);
    return status == PSA_SUCCESS ? (int) made : -1;
}

static bool public_of(const uint8_t secret[SESSION_KEY], uint8_t public[SESSION_KEY])
{
    static const uint8_t BASE[SESSION_KEY] = {9};
    return pair_multiply(secret, BASE, public);
}

bool session_begin(session_t *session, size_t max)
{
    *session = (session_t) {.max = max, .text = malloc(max + SESSION_PART_DOWN + 2)};
    return session->text != NULL;
}

void session_end(session_t *session)
{
    if (session->text) {
        join_wipe(session->text, session->max + SESSION_PART_DOWN + 2);
        free(session->text);
    }
    join_wipe(session, sizeof *session);
}

static void opening_wipe(session_t *session)
{
    join_wipe(session->once, sizeof session->once);
    join_wipe(session->chain, sizeof session->chain);
    join_wipe(session->hash, sizeof session->hash);
    session->opening = false;
}

size_t session_hello(session_t *session, const session_ends_t *ends, session_random_t random_fill, const char *payload, uint8_t *out)
{
    static const char NAME[SESSION_KEY] = "Noise_KK_25519_AESGCM_SHA256";
    state_t state;
    uint8_t *own = out + 2, *sealed = own + SESSION_KEY;
    int made = -1;
    opening_wipe(session);
    if (!random_fill(session->once, sizeof session->once)) return 0;
    memcpy(state.hash, NAME, sizeof state.hash);
    memcpy(state.chain, NAME, sizeof state.chain);
    out[0] = 3;
    out[1] = 1;
    if (mix_hash(&state, ends->prologue, strlen(ends->prologue)) && public_of(ends->link, own) && mix_hash(&state, own, SESSION_KEY) &&
        mix_hash(&state, ends->mcp_public, SESSION_KEY) && public_of(session->once, own) && mix_hash(&state, own, SESSION_KEY) &&
        mix_key(&state, session->once, ends->mcp_public) && mix_key(&state, ends->link, ends->mcp_public)) {
        made = crypt(true, state.key, 0, state.hash, SESSION_KEY, payload, strlen(payload), sealed, SESSION_HELLO - 2 - SESSION_KEY);
    }
    session->opening = made > 0 && mix_hash(&state, sealed, (size_t) made);
    memcpy(session->chain, state.chain, SESSION_KEY);
    memcpy(session->hash, state.hash, SESSION_KEY);
    join_wipe(&state, sizeof state);
    if (!session->opening) opening_wipe(session);
    return session->opening ? 2 + SESSION_KEY + (size_t) made : 0;
}

int session_welcome_open(const session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload,
                         uint8_t up[SESSION_KEY], uint8_t down[SESSION_KEY])
{
    payload[0] = '\0';
    if (!session->opening || length < 2 + SESSION_KEY + TAG || length > SESSION_HANDSHAKE || message[0] != 3 || message[1] != 2) return -1;
    const uint8_t *theirs = message + 2;
    state_t state;
    int made = -1;
    memcpy(state.chain, session->chain, SESSION_KEY);
    memcpy(state.hash, session->hash, SESSION_KEY);
    if (mix_hash(&state, theirs, SESSION_KEY) && mix_key(&state, session->once, theirs) && mix_key(&state, ends->link, theirs)) {
        made = crypt(false, state.key, 0, state.hash, SESSION_KEY, theirs + SESSION_KEY, length - 2 - SESSION_KEY, (uint8_t *) payload, SESSION_HANDSHAKE - 1);
    }
    if (made >= 0 && !derive(state.chain, NULL, 0, up, down)) made = -1;
    payload[made > 0 ? made : 0] = '\0';
    join_wipe(&state, sizeof state);
    return made;
}

static void on_no(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    (void) path, (void) data, (void) length, (void) truncated;
    *(session_welcome_t *) context = SESSION_REFUSED;
}

/* A welcome's payload: an object, which refuses where it has a `no`. */
static session_welcome_t payload_read(const char *payload)
{
    static const char *const PATHS[] = {"/no"};
    char scratch[16];
    session_welcome_t said = SESSION_LIVE;
    json_stream_t *stream = payload[0] == '{' ? json_stream_open(PATHS, 1, scratch, sizeof scratch, on_no, &said) : NULL;
    if (!stream) return SESSION_DROPPED;
    json_stream_options(stream, JSON_STREAM_CONTAINERS);
    if (!json_stream_feed(stream, payload, strlen(payload)) || !json_stream_end(stream)) said = SESSION_DROPPED;
    json_stream_close(stream);
    return said;
}

session_welcome_t session_welcome(session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload)
{
    uint8_t up[SESSION_KEY], down[SESSION_KEY];
    session_welcome_t said = SESSION_DROPPED;
    if (session_welcome_open(session, ends, message, length, payload, up, down) > 0) said = payload_read(payload);
    if (said != SESSION_DROPPED) opening_wipe(session);
    if (said == SESSION_LIVE) {
        memcpy(session->up, up, SESSION_KEY);
        memcpy(session->down, down, SESSION_KEY);
        session->next_up = session->next_down = 0;
        session->gathering = false;
        session->live = true;
    }
    join_wipe(up, sizeof up);
    join_wipe(down, sizeof down);
    return said;
}

/* `<expiry>.<kind>.` at the text's start: its length, or 0. */
static size_t head_read(const uint8_t *text, size_t length, uint64_t *expiry, char kind[SESSION_KIND])
{
    size_t at = 0, letters = 0;
    for (*expiry = 0; at < length && at < 16 && text[at] >= '0' && text[at] <= '9'; at++) *expiry = *expiry * 10 + (text[at] - '0');
    if (!at || text[0] == '0' || at == length || text[at++] != '.') return 0;
    for (; at < length && letters < SESSION_KIND - 1 && ((text[at] >= 'a' && text[at] <= 'z') || text[at] == '-'); at++) kind[letters++] = (char) text[at];
    kind[letters] = '\0';
    return letters && at < length && text[at] == '.' ? at + 1 : 0;
}

bool session_take(session_t *session, const uint8_t *part, size_t length, uint32_t now, session_message_t *message)
{
    uint64_t n = 0, expiry;
    if (!session->live || length < HEAD + 1 + TAG || length > HEAD + 1 + SESSION_PART_DOWN + TAG || part[0] != 3 || part[1] != 3) return false;
    for (size_t index = 2; index < HEAD; index++) n = n << 8 | part[index];
    if (n < session->next_down || n > UINT32_MAX) return false;
    if (!session->gathering) session->length = 0;
    uint8_t *piece = session->text + session->length;   /* behind what is gathered, where a false one spoils nothing */
    int made = crypt(false, session->down, n, NULL, 0, part + HEAD, length - HEAD, piece, SESSION_PART_DOWN + 1);
    if (made < 1) return false;
    bool follows = n == session->next_down;
    session->next_down = n + 1;
    uint8_t flags = *piece;
    size_t count = (size_t) made - 1;
    if (flags & 1) {
        session->length = 0;
        session->number = (uint32_t) n;
        session->gathering = true;
    }
    session->gathering = session->gathering && flags <= 3 && (follows || flags & 1) && session->length + count <= session->max;
    if (!session->gathering) return false;
    memmove(session->text + session->length, piece + 1, count);
    session->length += count;
    size_t head = head_read(session->text, session->length, &expiry, message->kind);
    session->gathering = head && !(flags & 2);
    if (!head || !(flags & 2) || expiry + TOLERANCE < now || expiry > (uint64_t) now + EXPIRY_ROOM + TOLERANCE) return false;
    session->text[session->length] = '\0';
    message->number = session->number;
    message->payload = (const char *) session->text + head;
    message->length = session->length - head;
    return true;
}

bool session_send(session_t *session, uint32_t expiry, const char *kind, const char *payload,
                  bool (*send)(void *context, const uint8_t *part, size_t length), void *context)
{
    enum { PLAIN = 1 + SESSION_PART_UP };
    uint8_t *plain = malloc(PLAIN + HEAD + PLAIN + TAG), *part = plain + PLAIN;
    size_t left = strlen(payload), filled = 0;
    bool good = plain && session->live && !session->sending;
    if (good) {
        filled = (size_t) snprintf((char *) plain + 1, SESSION_PART_UP, "%lu.%.16s.", (unsigned long) expiry, kind);
        plain[0] = 1;
        good = session->sending = filled + left <= SESSION_MESSAGE_UP;
    }
    while (good) {
        size_t count = left < SESSION_PART_UP - filled ? left : SESSION_PART_UP - filled;
        memcpy(plain + 1 + filled, payload, count);
        payload += count;
        left -= count;
        plain[0] |= left ? 0 : 2;
        uint64_t n = session->next_up++;
        part[0] = part[1] = 3;
        for (size_t index = 0; index < 8; index++) part[2 + index] = (uint8_t) (n >> (56 - 8 * index));
        int made = n > UINT32_MAX ? -1 : crypt(true, session->up, n, NULL, 0, plain, 1 + filled + count, part + HEAD, PLAIN + TAG);
        good = made > 0 && send(context, part, HEAD + (size_t) made);
        /* `send` may have ended this session or begun another, whose keys the rest is not for */
        if (!good || !left || !session->live || session->next_up != n + 1) {
            good = good && !left;
            session->sending = false;
            break;
        }
        plain[0] = filled = 0;
    }
    if (plain) join_wipe(plain, PLAIN);   /* it may hold what somebody typed */
    free(plain);
    return good;
}
