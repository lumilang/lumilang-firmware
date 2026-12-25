#pragma once
/* @req PROV-2 @req SEC-36
 * A panel joins a server on its LAN: the servers a browse found, the code window, and the check of the server's signed
 * answer. Pure: no network, no keep; mqtt_link_lan.c browses, mqtt_link_guest.c carries the guest session. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mqtt_link_keep.h"

#define JOIN_BROWSE_MS 10000
#define JOIN_SERVERS_MAX 8
#define JOIN_NAME_MAX 48            /* a TXT name longer than this is cut, never refused */
#define JOIN_CODE_DIGITS 6
#define JOIN_NONCE_HEX 16
#define JOIN_MAC_HEX 64
#define JOIN_WINDOW_SECONDS 600
#define JOIN_ADOPT_MAX 512          /* "<mac>.<json>"; the json carries a uri, a login and a password */
#define JOIN_CHALLENGE_HEX 32
#define JOIN_VERIFY_NONCE_HEX 32
#define JOIN_KEY_HEX 64             /* the pairing key a server sends with the login */
#define JOIN_REPLY_MAX (JOIN_MAC_HEX + 14)
#define JOIN_GUEST "guest"

typedef struct {
    char id[MQTT_LINK_ID_MAX];      /* the server's own id, TXT `id` */
    char name[JOIN_NAME_MAX];       /* JSON-safe: a quote, backslash or control byte became '?' */
    char uri[MQTT_LINK_URI_MAX];    /* where its broker listens: mqtt://host:port or ws://host:port/path */
} join_server_t;

typedef struct {
    const char *key;
    const char *value;              /* NULL for a key with no `=` */
} join_text_t;

/* One answered record as a row: TXT v=1, an id, a name and tr mqtt or ws (ws with a path). False for a record the
 * panel skips. */
bool join_record_take(const join_text_t *texts, size_t count, const char *host, uint16_t port, join_server_t *row);

/* `row` appended unless a row with its id and address is listed or the list is full; the new count. A second address
 * under one id is listed too: a fake answer with a server's id cannot hide that server. */
size_t join_rows_add(join_server_t *rows, size_t count, const join_server_t *row);

/* A typed `host[:port]`, or a whole mqtt:// or ws:// address, as a row with no id; false when it is not one. */
bool join_typed_take(const char *typed, join_server_t *row);

typedef struct {
    char code[JOIN_CODE_DIGITS + 1];
    char nonce[JOIN_NONCE_HEX + 1];
    bool challenged;                /* its one proof is out: one proof lets its holder try every code offline */
} join_window_t;

/* A fresh code and nonce from `random_word`, no proof out. */
void join_window_open(join_window_t *window, uint32_t (*random_word)(void));

typedef struct {
    char uri[MQTT_LINK_URI_MAX];
    char login[MQTT_LINK_ID_MAX];
    char password[MQTT_LINK_PASS_MAX];
    char server[MQTT_LINK_ID_MAX];
    char key[JOIN_KEY_HEX + 1];     /* the pairing key: a moved server proves it (join_verify_matches) */
} join_login_t;

typedef enum {
    JOIN_CHALLENGED,    /* the window's first `c.<challenge>`: `reply` holds the proof of the code */
    JOIN_ADOPTED,       /* the MAC verified and the body named this server: `login` holds what to keep */
    JOIN_RENEWED,       /* `wrong`, a second challenge or a refused body: the window has a new code and nonce */
    JOIN_IGNORED,       /* nothing the panel answers */
} join_verdict_t;

/* One dn/adopt against the open window: its first `c.<32 hex>` is answered with {"proof"}, and `<64 hex mac>.<json>`
 * is read only after its MAC under the code verifies; its `server` must equal `server_id` when the row has one. Anything
 * else draws a new code. `reply` (JOIN_REPLY_MAX) is what goes on up/adopt, empty for nothing. */
join_verdict_t join_adopt_take(join_window_t *window, const char *server_id, const char *payload, size_t length,
                               join_login_t *login, char *reply, uint32_t (*random_word)(void));

/* `endpoint` is the host:port the panel dialed; true when `answer` is the 64 hex HMAC(key, "verify." nonce "." server
 * "." endpoint). */
bool join_verify_matches(const char *key, const char *nonce, const char *server, const char *endpoint,
                         const char *answer, size_t length);

/* HMAC-SHA256 under `key` over the parts joined by '.' into `mac`; false when PSA fails (mqtt_link_mac.c). */
bool join_mac(const char *key, const char *const *parts, size_t count, uint8_t mac[32]);
/* True when `mac` is that HMAC, compared in constant time. */
bool join_mac_verify(const char *key, const char *const *parts, size_t count, const uint8_t mac[32]);
