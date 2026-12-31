/* @req SEC-45. X25519, AES-256-GCM, SHA-256 and HMAC are PSA's, reached as mqtt-link's code exchange reaches them. */
#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mqtt_link_join.h"
#include "mqtt_link_pair.h"
#include "psa/crypto.h"

enum { TAG = 16, HEAD = 10, PROLOGUE_ROOM = 256, TOLERANCE = 30, EXPIRY_ROOM = 300 };   /* clock_tolerance_s, frame_expiry_max_s */

static void mix_hash(session_state_t *state, const void *data, size_t length)
{
    uint8_t text[SESSION_KEY + PROLOGUE_ROOM];
    if (length > PROLOGUE_ROOM) {
        state->bad = true;
        return;
    }
    memcpy(text, state->hash, SESSION_KEY);
    memcpy(text + SESSION_KEY, data, length);
    state->bad |= !join_sha256(text, SESSION_KEY + length, state->hash);
}

/* HKDF() with two outputs, as Noise's section 4.3 spells it; the first may take the chain's place. */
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

static void mix_key(session_state_t *state, const uint8_t secret[SESSION_KEY], const uint8_t public[SESSION_KEY])
{
    uint8_t shared[SESSION_KEY];
    state->bad |= !pair_multiply(secret, public, shared) || !derive(state->chain, shared, sizeof shared, state->chain, state->key);
    join_wipe(shared, sizeof shared);
}

/* AES-256-GCM with Noise's nonce: 4 zero bytes, then the number as a part carries it, its highest byte first; without a `part` the number
 * is 0 and the exchange's hash is sealed in. `room` is of `out`; the length made, or -1. */
static int crypt(bool seal, const uint8_t key[SESSION_KEY], const uint8_t *part, const uint8_t *hash, const uint8_t *in, size_t length, uint8_t *out, size_t room)
{
    uint8_t nonce[12] = {0};
    psa_key_id_t id;
    size_t made = 0;
    if (part) memcpy(nonce + 4, part + 2, 8);
    if (!join_key_import(PSA_KEY_TYPE_AES, PSA_ALG_GCM, seal ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT, key, SESSION_KEY, &id)) return -1;
    psa_status_t status = (seal ? psa_aead_encrypt : psa_aead_decrypt)(id, PSA_ALG_GCM, nonce, sizeof nonce, hash, hash ? SESSION_KEY : 0, in, length, out, room, &made);
    psa_destroy_key(id);
    return status == PSA_SUCCESS ? (int) made : -1;
}

/* The public key of `secret`, into `public` and into the hash. */
static void mix_own(session_state_t *state, const uint8_t secret[SESSION_KEY], uint8_t public[SESSION_KEY])
{
    static const uint8_t BASE[SESSION_KEY] = {9};
    state->bad |= !pair_multiply(secret, BASE, public);
    mix_hash(state, public, SESSION_KEY);
}

void session_done(session_t *session)
{
    if (session->text) join_wipe(session->text, session->length);
    free(session->text);
    session->text = NULL;
    session->length = 0;
    session->gathering = false;
}

void session_end(session_t *session)
{
    session_done(session);
    size_t max = session->max;
    join_wipe(session, sizeof *session);
    session->max = max;
}

size_t session_hello(session_t *session, const session_ends_t *ends, session_random_t random_fill, const char *payload, uint8_t *out)
{
    static const char NAME[SESSION_KEY] = "Noise_KK_25519_AESGCM_SHA256";
    session_state_t *state = &session->opening.state;
    uint8_t *once = session->opening.once, *own = out + 2, *sealed = own + SESSION_KEY;
    join_wipe(&session->opening, sizeof session->opening);
    if (!random_fill(once, SESSION_KEY)) return 0;
    memcpy(state->hash, NAME, SESSION_KEY);
    memcpy(state->chain, NAME, SESSION_KEY);
    out[0] = 3;
    out[1] = 1;
    mix_hash(state, ends->prologue, strlen(ends->prologue));
    mix_own(state, ends->link, own);
    mix_hash(state, ends->mcp_public, SESSION_KEY);
    mix_own(state, once, own);
    mix_key(state, once, ends->mcp_public);
    mix_key(state, ends->link, ends->mcp_public);
    int made = crypt(true, state->key, NULL, state->hash, (const uint8_t *) payload, strlen(payload), sealed, SESSION_HELLO - 2 - SESSION_KEY);
    mix_hash(state, sealed, (size_t) made);   /* -1 is too long for it */
    if (state->bad) {
        join_wipe(&session->opening, sizeof session->opening);
        return 0;
    }
    session->opening.ready = true;
    return 2 + SESSION_KEY + (size_t) made;
}

int session_welcome_open(const session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload,
                         uint8_t up[SESSION_KEY], uint8_t down[SESSION_KEY])
{
    payload[0] = '\0';
    if (!session->opening.ready || length < 2 + SESSION_KEY + TAG || length > SESSION_HANDSHAKE || message[0] != 3 || message[1] != 2) return -1;
    const uint8_t *theirs = message + 2;
    session_state_t state = session->opening.state;
    mix_hash(&state, theirs, SESSION_KEY);
    mix_key(&state, session->opening.once, theirs);
    mix_key(&state, ends->link, theirs);
    int made = state.bad ? -1 : crypt(false, state.key, NULL, state.hash, theirs + SESSION_KEY, length - 2 - SESSION_KEY, (uint8_t *) payload, SESSION_HANDSHAKE - 1);
    if (made >= 0 && !derive(state.chain, NULL, 0, up, down)) made = -1;
    payload[made > 0 ? made : 0] = '\0';
    join_wipe(&state, sizeof state);
    return made;
}

session_welcome_t session_welcome(session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload)
{
    uint8_t keys[2][SESSION_KEY];
    session_welcome_t said = SESSION_DROPPED;
    if (session_welcome_open(session, ends, message, length, payload, keys[0], keys[1]) >= 0) {
        if (!strcmp(payload, "{}")) said = SESSION_LIVE;
        else if (!strncmp(payload, "{\"no\":", 6)) said = SESSION_REFUSED;
    }
    if (said != SESSION_DROPPED) join_wipe(&session->opening, sizeof session->opening);
    if (said == SESSION_LIVE) {
        memcpy(session->up, keys[0], SESSION_KEY);
        memcpy(session->down, keys[1], SESSION_KEY);
        session->next_up = session->next_down = 0;
        session->spent_up = session->spent_down = session->gathering = false;
        session->live = true;
    }
    join_wipe(keys, sizeof keys);
    return said;
}

/* `<expiry>.<kind>.` at the start of a text with a NUL behind it: its length, or 0. */
static size_t head_read(const char *text, unsigned long *expiry, char kind[SESSION_KIND])
{
    char *at;
    size_t letters = 0;
    *expiry = strtoul(text, &at, 10);
    if (text[0] < '1' || text[0] > '9' || *at != '.') return 0;
    for (at++; letters < SESSION_KIND - 1 && ((*at >= 'a' && *at <= 'z') || *at == '-');) kind[letters++] = *at++;
    kind[letters] = '\0';
    return letters && *at == '.' ? (size_t) (at + 1 - text) : 0;
}

/* Decrypts a part behind what is gathered, where a false one spoils nothing, its flags before its text; NULL: not a good one. Only a good one's
 * `number` counts; `follows`: it goes on with what is gathered. */
static uint8_t *part_open(session_t *session, const uint8_t *part, size_t length, uint32_t *number, bool *follows)
{
    static const uint8_t START[] = {3, 3, 0, 0, 0, 0};   /* no number needs more than its last four bytes */
    if (!session->live || length < HEAD + 1 + TAG || length > HEAD + 1 + SESSION_PART_DOWN + TAG || memcmp(part, START, sizeof START)) return NULL;
    uint32_t n = (uint32_t) part[6] << 24 | (uint32_t) part[7] << 16 | (uint32_t) part[8] << 8 | part[9];
    if (session->spent_down || n < session->next_down) return NULL;
    if (!session->gathering) session_done(session);
    size_t opened = length - HEAD - TAG;   /* its flags too, whose byte becomes the NUL's */
    uint8_t *text = realloc(session->text, session->length + opened + 1);
    if (!text) return NULL;
    session->text = text;
    uint8_t *piece = text + session->length;
    int made = crypt(false, session->down, part, NULL, part + HEAD, length - HEAD, piece, opened);
    if (made < 1) return NULL;
    *follows = session->gathering && n == session->next_down;
    *number = n;
    session->next_down = n + 1;
    session->spent_down = !session->next_down;
    return piece;
}

static bool part_take(session_t *session, const uint8_t *part, size_t length, uint32_t now, session_message_t *message)
{
    uint32_t n;
    bool follows;
    uint8_t *piece = part_open(session, part, length, &n, &follows);
    if (!piece) return false;
    uint8_t flags = *piece;
    size_t count = length - HEAD - 1 - TAG;
    if (flags & 1) {
        session->length = 0;
        session->number = n;
        follows = true;
    }
    session->gathering = false;
    if (!follows || flags > 3 || session->length + count > session->max) return false;
    memmove(session->text + session->length, piece + 1, count);
    session->length += count;
    session->text[session->length] = '\0';
    unsigned long expiry;
    size_t head = head_read((const char *) session->text, &expiry, message->kind);
    /* Looked at with every part: a message without an end is kept no longer than one may last. */
    if (!head || expiry > (unsigned long) now + EXPIRY_ROOM + TOLERANCE) return false;
    session->gathering = !(flags & 2);
    session->expiry = expiry;
    if (session->gathering || expiry + TOLERANCE < now) return false;
    message->number = session->number;
    message->payload = (const char *) session->text + head;
    message->length = session->length - head;
    return true;
}

bool session_take(session_t *session, const uint8_t *part, size_t length, uint32_t now, session_message_t *message)
{
    bool whole = part_take(session, part, length, now, message);
    if (!whole) session_tick(session, now);
    return whole;
}

void session_tick(session_t *session, uint32_t now)
{
    if (!session->gathering || session->expiry + TOLERANCE < now) session_done(session);
}

bool session_send(session_t *session, uint32_t expiry, const char *kind, const char *payload,
                  bool (*send)(void *context, const uint8_t *part, size_t length), void *context)
{
    enum { PLAIN = 1 + SESSION_PART_UP };
    size_t left = strlen(payload);
    uint8_t *plain = session->live && !session->sending && !session->spent_up ? malloc(PLAIN + HEAD + PLAIN + TAG) : NULL;
    if (!plain) return false;
    uint8_t *part = plain + PLAIN;
    size_t filled = 1 + (size_t) snprintf((char *) plain + 1, SESSION_PART_UP, "%lu.%.16s.", (unsigned long) expiry, kind);
    uint8_t flags = 1;
    bool good = filled - 1 + left <= SESSION_MESSAGE_UP;
    session->sending = good;
    while (good) {
        size_t count = left < PLAIN - filled ? left : PLAIN - filled;
        memcpy(plain + filled, payload, count);
        payload += count;
        left -= count;
        plain[0] = flags | (left ? 0 : 2);
        uint32_t n = session->next_up++;
        session->spent_up = !session->next_up;
        const uint8_t head[HEAD] = {3, 3, 0, 0, 0, 0, (uint8_t) (n >> 24), (uint8_t) (n >> 16), (uint8_t) (n >> 8), (uint8_t) n};
        memcpy(part, head, HEAD);
        int made = crypt(true, session->up, part, NULL, plain, filled + count, part + HEAD, PLAIN + TAG);
        good = made > 0 && send(context, part, HEAD + (size_t) made);
        /* `send` may have ended this session or begun another, whose keys the rest is not for */
        if (!good || !left || !session->live || !session->next_up || session->next_up != n + 1) {
            good = good && !left;
            session->sending = false;
            break;
        }
        flags = 0;
        filled = 1;
    }
    join_wipe(plain, PLAIN);   /* it may hold what somebody typed */
    free(plain);
    return good;
}
