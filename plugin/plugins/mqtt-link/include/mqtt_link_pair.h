#pragma once
/* @req SEC-36. The panel's side of CPace-X25519-SHA512 (draft-irtf-cfrg-cpace-21), one exchange at a time: the six digits
 * give both sides one secret, or two that differ. mqtt_link_join.c reads the messages; nothing here knows them. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAIR_NONCE 16
#define PAIR_SHARE 32
#define PAIR_SECRET 64
#define PAIR_TAG 32

/* Fills `count` bytes from the hardware's random numbers (esp_fill_random). */
typedef void (*pair_random_t)(void *bytes, size_t count);

typedef struct {
    const char *code, *panel, *server;      /* the texts both sides bind */
    uint8_t panel_nonce[PAIR_NONCE], server_nonce[PAIR_NONCE], server_share[PAIR_SHARE];
} pair_exchange_t;

/* This side's share into `share` and what both sides then hold into `secret`; false, with neither to be sent or used,
 * when the server's share is of low order or the arithmetic failed. */
bool pair_answer(const pair_exchange_t *exchange, pair_random_t random_fill, uint8_t share[PAIR_SHARE], uint8_t secret[PAIR_SECRET]);

/* The server's `tag` over `sealed` checked in constant time, then the text it seals into `text`, ended by a NUL. */
bool pair_open(const uint8_t secret[PAIR_SECRET], const uint8_t tag[PAIR_TAG], const uint8_t *sealed, size_t length, char *text, size_t room);

/* The tag that tells the server this panel took the login. */
bool pair_confirm(const uint8_t secret[PAIR_SECRET], uint8_t tag[PAIR_TAG]);

/* The key a moved server later proves (join_verify_matches). */
bool pair_key(const uint8_t secret[PAIR_SECRET], uint8_t key[PAIR_TAG]);

/* The draft's calculate_generator and scalar_mult_vfy, for its vectors. */
bool pair_generator(const uint8_t *password, size_t password_length, const uint8_t *context, size_t context_length,
                    const uint8_t *session, size_t session_length, uint8_t point[PAIR_SHARE]);
bool pair_multiply(const uint8_t scalar[PAIR_SHARE], const uint8_t point[PAIR_SHARE], uint8_t out[PAIR_SHARE]);
