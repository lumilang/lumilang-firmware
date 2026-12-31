#pragma once
/* @req SEC-45. The panel's half of a session with the AI service: lumilang-interfaces/mcp-panel/CONTRACT.md, section 3. The exchange is
 * Noise_KK_25519_AESGCM_SHA256 of the Noise Protocol Framework, revision 34, with the panel as its initiator; names in capitals in
 * session.c are that text's. Pure: the caller moves the bytes, tells the time and holds the lasting keys. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Fills `count` bytes from the generator PSA uses, seeded while an entropy source was on; false: it could not. */
typedef bool (*session_random_t)(void *bytes, size_t count);

#define SESSION_KEY 32
#define SESSION_PART_UP 1024      /* values.json: part_up_max */
#define SESSION_PART_DOWN 4096    /* part_down_max */
#define SESSION_HANDSHAKE 256     /* handshake_message_max */
#define SESSION_MESSAGE_UP 8192   /* message_up_whole_max */
#define SESSION_KIND 17
#define SESSION_HELLO 128         /* room for a hello */

typedef struct {
    uint8_t link[SESSION_KEY];          /* the panel's own, secret */
    uint8_t mcp_public[SESSION_KEY];
    const char *prologue;               /* `lumilang-mcp-3`, service, panel id, pairing id */
} session_ends_t;

/* What an exchange computes with. `bad`: a step could not be made, and nothing of it counts. */
typedef struct {
    uint8_t chain[SESSION_KEY], hash[SESSION_KEY], key[SESSION_KEY];
    bool bad;
} session_state_t;

typedef struct {
    struct {
        uint8_t once[SESSION_KEY];
        session_state_t state;
        bool ready;
    } opening;                          /* a hello that waits for its welcome */
    bool live;
    bool sending;                       /* inside session_send() */
    uint8_t up[SESSION_KEY], down[SESSION_KEY];     /* while live */
    uint32_t next_up, next_down;
    bool spent_up, spent_down;          /* the last number is used: nothing more goes this way */
    uint8_t *text;                      /* what is gathered, or the last message; NULL while nothing comes */
    size_t max, length;                 /* the largest message taken; what is gathered of the one that comes */
    bool gathering;
    uint32_t number;                    /* of that one */
    unsigned long expiry;
} session_t;

typedef struct {
    uint32_t number;
    char kind[SESSION_KIND];
    const char *payload;                /* in the session's text, with a NUL behind it */
    size_t length;
} session_message_t;

typedef enum { SESSION_DROPPED, SESSION_LIVE, SESSION_REFUSED } session_welcome_t;

/* A session begins as zeros and `max`. Wipes everything but that, also what an exchange or a session holds. */
void session_end(session_t *session);

/* A new hello into `out` (SESSION_HELLO); 0: it could not. The session that is live stays so. */
size_t session_hello(session_t *session, const session_ends_t *ends, session_random_t random_fill, const char *payload, uint8_t *out);
/* A welcome, its two first bytes too. SESSION_LIVE: the new session took the place of the old one, whose open questions end. SESSION_REFUSED:
 * `payload` says why, and nothing else changed. `payload` has SESSION_HANDSHAKE bytes. */
session_welcome_t session_welcome(session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload);
/* What session_welcome() reads one with, for the published vectors, whose payloads are no JSON: the payload's length and the keys, or -1. */
int session_welcome_open(const session_t *session, const session_ends_t *ends, const uint8_t *message, size_t length, char *payload,
                         uint8_t up[SESSION_KEY], uint8_t down[SESSION_KEY]);

/* The message last taken was dealt with: its memory goes. */
void session_done(session_t *session);
/* Throws half a message away when its expiry passed, and memory nothing is gathered in. */
void session_tick(session_t *session, uint32_t now);
/* A part that came; true when it was the last of a good message. The message lies in memory
 * the next call gives back, also for a forged part: what is kept beyond it, a design that waits for a press above all, is a tree of its own,
 * and that very tree is judged and drawn. False without memory, as for a part that got lost. */
bool session_take(session_t *session, const uint8_t *part, size_t length, uint32_t now, session_message_t *message);
/* Sends a message in as many parts as it takes, each handed to `send`; false: no live session, a message too large, or a part
 * could not leave. One task alone calls the functions of a session: two at once would use one number twice, which breaks AES-GCM. */
bool session_send(session_t *session, uint32_t expiry, const char *kind, const char *payload,
                  bool (*send)(void *context, const uint8_t *part, size_t length), void *context);
