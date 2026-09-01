#pragma once
/*
 * What the Samsung TV plugin decides without a socket.
 *
 * Everything in samsung_tv.c that is a question about bytes rather than
 * about the network lives here: which key name a verb becomes, what a key
 * message looks like on the wire, what the TV's first message on the
 * channel means, what happens to the stored token when it does, and what
 * the device-info and volume replies say. None of it touches lwIP, NVS,
 * FreeRTOS or a log, so plugin/test/test_samsung_proto.c can compile this
 * half with cc and ask it the questions the mock cannot be asked in a
 * millisecond, and the questions the mock has no mode for at all (it never
 * refuses a token; the lifecycle below is asked to).
 *
 * The rule of the split: this file may be wrong about the TV, and the
 * conformance suite against the mock catches that; samsung_tv.c may be
 * wrong about the network, and the bench loop catches that. Neither can
 * catch the other's mistakes, which is why there are two.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The TV's tokens are eight decimal digits today (reference finding 4);
 * the room is for a newer set that issues something longer, not a promise
 * about the format. */
#define TV_TOKEN_LEN 32

/* ------------------------------------------------------------ keys ------ */

/* The keys the view offers, by the verb its buttons emit, and the TV's own
 * name for each (KEYS.md). Index 0 and 1 are the volume keys; the view
 * feeds back locally on those two before the read-back confirms. */
typedef struct { const char *verb; const char *key; } tv_key_t;
extern const tv_key_t TV_KEYS[];
extern const size_t   TV_N_KEYS;

/* Index into TV_KEYS for a verb without its "key." prefix, or -1. */
int tv_key_index(const char *verb);

/* KEYS.md rule 5: power and source can ruin an evening from a brushed
 * encoder, so the view asks twice. Which keys those are is decided here so
 * the test can pin them down. */
bool tv_key_guarded(int idx);

/* +1 for volume up, -1 for volume down, 0 for anything else. */
int tv_key_level(int idx);

/* The message the channel carries for one key, exactly as the reference
 * sends it. Returns the length, or 0 when it would not fit. */
size_t tv_key_message(const char *key, char *out, size_t n);

/* --------------------------------------------------------- channel ------ */

/* The upgrade path for the remote channel: the fixed endpoint, this
 * panel's name for the TV's prompt, and the token when there is one. This
 * is the only place the token is put into anything that leaves the device,
 * and the capability that carries it never logs a path. Returns the
 * length, or 0 when it would not fit. */
size_t tv_channel_path(const char *token, char *out, size_t n);

/* The TV's first message on the channel, sorted into what matters. A
 * connect that carries a token is a pairing the owner just accepted; the
 * token is copied into `issued`, which is emptied otherwise. */
typedef enum {
    TV_HELLO_NOISE,          /* client lists, timeouts: keep waiting */
    TV_HELLO_CONNECT,        /* ms.channel.connect: keys may follow */
    TV_HELLO_UNAUTHORIZED,   /* ms.channel.unauthorized: the owner said no */
} tv_hello_t;
tv_hello_t tv_parse_hello(const char *msg, char *issued, size_t n);

/* --------------------------------------------------------- pairing ------ */

/* The credential: the token the owner granted, and the fingerprint of the
 * certificate that was on the wire when they did. A pin without a token
 * is meaningless, and a token over TLS without a pin would be a token any
 * device with the TV's address could collect - so the two are one value
 * and change together. */
typedef struct {
    char    token[TV_TOKEN_LEN];
    uint8_t pin[32];
    bool    has_pin;
} tv_pairing_t;

/* What happened on the channel, as far as the credential is concerned. */
typedef enum {
    TV_OUTCOME_CONNECT,        /* the TV accepted; `issued` may carry a new token */
    TV_OUTCOME_UNAUTHORIZED,   /* the TV refused this panel */
    TV_OUTCOME_CLOSED,         /* the TV hung up before answering */
    TV_OUTCOME_TIMEOUT,        /* the prompt went unanswered */
    TV_OUTCOME_PAIR_AGAIN,     /* the owner asked to pair afresh */
} tv_outcome_t;

/* Apply an outcome to the credential. Returns true when the credential
 * changed and must be written back - the caller owns the storage, this
 * owns the decision of what is still worth keeping. `tls` says whether the
 * channel this happened on was the pinned kind; `seen` is the fingerprint
 * the capability reported for it, consulted only when a token is issued. */
bool tv_pairing_apply(tv_pairing_t *p, tv_outcome_t what, const char *issued,
                      bool tls, const uint8_t seen[32]);

/* ----------------------------------------------------- device info ------ */

typedef struct {
    char    name[32];     /* device.name, or modelName when there is none */
    uint8_t mac[6];
    bool    has_mac;      /* device.wifiMac parsed */
    bool    on;           /* PowerState is "on", or absent (older firmware) */
} tv_device_t;

/* GET /api/v2/ as a Samsung TV answers it. False when the body is not one
 * - no JSON, no `device`, no `modelName` - which is how discovery tells a
 * TV from whatever else answered ssdp:all on port 8001. */
bool tv_parse_device(const char *json, tv_device_t *out);

/* "04:B9:E3:00:00:01" into six bytes; false for anything else. */
bool tv_parse_mac(const char *s, uint8_t out[6]);

/* ------------------------------------------------------------ SOAP ------ */

/* The integer inside <want> in a RenderingControl reply; false when the
 * reply is a UPnP fault or does not carry the element. */
bool tv_soap_value(const char *reply, const char *want, int *out);
