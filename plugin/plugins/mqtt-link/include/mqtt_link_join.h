#pragma once
/* @req PROV-2 @req SEC-36
 * A panel joins a server on its LAN: the servers a browse found, the code window, and the messages of the exchange that
 * checks the code (mqtt_link_pair.h). Pure: no network, no keep; mqtt_link_lan.c browses, mqtt_link_guest.c carries it. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mqtt_link_keep.h"
#include "mqtt_link_pair.h"

#define JOIN_BROWSE_MS 10000
#define JOIN_SERVERS_MAX 8
#define JOIN_HOST_ROWS_MAX 2          /* of them at one address: a host that names more hides no other */
#define JOIN_NAME_MAX 48            /* a TXT name longer than this is cut, never refused */
#define JOIN_CODE_DIGITS 6
#define JOIN_TRIES 3                /* exchanges a code allows, over every server together */
#define JOIN_SERVER_TRIES 9         /* exchanges one server may begin while the panel pairs: three codes' worth */
#define JOIN_WINDOW_SECONDS 600
#define JOIN_ADOPT_MAX 900          /* the sealed login in hex, or a begin */
#define JOIN_VERIFY_NONCE_HEX 32
#define JOIN_KEY_HEX (2 * PAIR_TAG)
#define JOIN_REPLY_MAX 80
#define JOIN_GUEST "guest"

typedef struct {
    char id[MQTT_LINK_ID_MAX];      /* the server's own id, TXT `id` */
    char name[JOIN_NAME_MAX];       /* JSON-safe: a quote, backslash or control byte became '?' */
    char uri[MQTT_LINK_URI_MAX];    /* where its broker listens: ws:// or wss://host:port/path, or mqtt://host:port */
    char secure[MQTT_LINK_URI_MAX]; /* its wss:// address: `uri` itself or TXT `tls`; "" when it has none */
    bool pairs;                     /* TXT `pair=2`, or typed: it may be offered the code */
} join_server_t;

typedef struct {
    const char *key;
    const char *value;              /* NULL for a key with no `=` */
} join_text_t;

/* One answered record as a row: TXT v=1, an id, a name, tr ws or wss and a path, or tr mqtt: the broker of
 * integration 0.3.0, which names no `pair`. False for a record the panel skips. */
bool join_record_take(const join_text_t *texts, size_t count, const char *host, uint16_t port, join_server_t *row);

/* `row` appended unless a row with its id and address is listed or the list is full; the new count. A second address
 * under one id is listed too: a fake answer with a server's id cannot hide that server. */
size_t join_rows_add(join_server_t *rows, size_t count, const join_server_t *row);

/* A typed address as a row with no id: `host[:port]` on Home Assistant's own port, 8123, or one copied from a browser
 * (http://, https://), or a whole ws:// or wss:// one; false when it is not one. */
bool join_typed_take(const char *typed, join_server_t *row);

/* cap_mqtt_own_address() */
bool join_own_take(const char *typed, char uri[MQTT_LINK_URI_MAX]);

/* One code, offered to every server at once. */
typedef struct {
    char code[JOIN_CODE_DIGITS + 1];
    char nonce[2 * PAIR_NONCE + 1];
    uint8_t tries;                  /* taken before the panel's share leaves: a server that then goes has used one */
    uint32_t round;                 /* counts the codes: an exchange begun under an earlier one answers nothing */
} join_window_t;

/* A fresh code and nonce with every try left. */
void join_window_open(join_window_t *window, pair_random_t random_fill);

/* What one server's exchange has come to. */
typedef struct {
    bool running;                   /* the panel's share is out: the next message is the login */
    uint32_t round;
    char server[MQTT_LINK_ID_MAX];  /* the id the server gave, which the secret binds */
    uint8_t secret[PAIR_SECRET];
} join_exchange_t;

typedef struct {
    char uri[MQTT_LINK_URI_MAX];
    char login[MQTT_LINK_ID_MAX];
    char password[MQTT_LINK_PASS_MAX];
    char server[MQTT_LINK_ID_MAX];
    char tls[MQTT_LINK_CN_MAX];     /* wss://: how its certificate is checked, `name:<host>` or `pin:<hash>` (mqtt_link_tls.h); else "" */
    char key[JOIN_KEY_HEX + 1];     /* the pairing key, never sent: a moved server proves it (join_verify_matches) */
} join_login_t;

typedef enum {
    JOIN_IGNORED,       /* nothing the panel answers */
    JOIN_ANSWERED,      /* `reply` holds the panel's share */
    JOIN_WRONG,         /* the code did not match; it stays on the glass */
    JOIN_RENEWED,       /* nor did the last try: the window has a new code and nonce */
    JOIN_ADOPTED,       /* `login` holds what to keep, `reply` the panel's tag */
} join_verdict_t;

/* One dn/adopt from the server `server_id` ("" for a typed address): `2.<nonce>.<share>.<server id>` begins an exchange,
 * in place of one the same server left; `<tag>.<sealed login>` ends it. `reply` (JOIN_REPLY_MAX) goes on up/adopt,
 * "" for nothing. */
join_verdict_t join_adopt_take(join_window_t *window, join_exchange_t *exchange, const char *panel_id, const char *server_id,
                               const char *payload, size_t length, join_login_t *login, char *reply, pair_random_t random_fill);

/* True for a wss:// address. */
bool join_secure(const char *uri);

/* `endpoint` is the host:port the panel dialed; true when `answer` is the 64 hex HMAC(key, "verify." nonce "." server
 * "." endpoint), or over TLS that of the same with "." tls behind it, then "." tls: how to check the certificate there. */
bool join_verify_matches(const char *key, const char *nonce, const char *server, const char *endpoint,
                         const char *answer, size_t length, char tls[MQTT_LINK_CN_MAX]);

/* A key for one PSA call, of the types psa/crypto.h names; psa_destroy_key ends it. */
bool join_key_import(uint16_t type, uint32_t algorithm, uint32_t usage, const uint8_t *key, size_t length, uint32_t *id);

/* HMAC-SHA256 under `key`; false when PSA fails (mqtt_link_mac.c). */
bool join_mac(const uint8_t *key, size_t key_length, const void *text, size_t length, uint8_t mac[32]);
/* SHA-256; false when PSA fails. */
bool join_sha256(const void *bytes, size_t length, uint8_t hash[32]);
/* Zeroes a secret; the compiler keeps the call. */
void join_wipe(void *secret, size_t length);
/* Compared in constant time. */
bool join_same(const uint8_t one[32], const uint8_t other[32]);
