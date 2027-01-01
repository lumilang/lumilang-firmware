/* @req PROV-2 @req SEC-36. The rows a browse found, the code window, and the messages that check the code. */
#include "mqtt_link_join.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hex_text.h"
#include "json_pick.h"

#define SERVER_PATH "/api/lumilang/mqtt"

static const char *text_value(const join_text_t *texts, size_t count, const char *key)
{
    for (size_t index = 0; index < count; index++) {
        if (texts[index].key && !strcmp(texts[index].key, key)) {
            return texts[index].value;
        }
    }
    return NULL;
}

/* Printable ASCII (0x21 to 0x7E) without the `refused` bytes. */
static bool printable(const char *text, const char *refused)
{
    for (; *text; text++) {
        if (*text <= ' ' || *text > '~' || strchr(refused, *text)) {
            return false;
        }
    }
    return true;
}

/* No byte a URI, a topic or a JSON string would read as structure. */
static bool plain(const char *text, size_t room)
{
    size_t length = text ? strlen(text) : 0;
    return length && length < room && printable(text, "\"\\/@#?+");
}

/* `text` into `out`, cut at a whole UTF-8 character when it does not fit; JSON-safe, so the screen's state needs no
 * escaping: a quote, backslash or control byte becomes '?'. */
static void copy_cut(char *out, size_t room, const char *text)
{
    size_t length = strlen(text);
    if (length >= room) {
        length = room - 1;
        while (length && ((unsigned char) text[length] & 0xC0) == 0x80) {
            length--;
        }
    }
    for (size_t index = 0; index < length; index++) {
        unsigned char letter = (unsigned char) text[index];
        out[index] = letter < ' ' || letter == '"' || letter == '\\' ? '?' : (char) letter;
    }
    out[length] = '\0';
}

static bool uri_make(char uri[MQTT_LINK_URI_MAX], const char *scheme, const char *host, unsigned long port, const char *path)
{
    if (!plain(host, MQTT_LINK_URI_MAX) || !port || port > 65535) {
        return false;
    }
    int written = snprintf(uri, MQTT_LINK_URI_MAX, "%s://%s:%lu%s", scheme, host, port, path);
    return written > 0 && written < MQTT_LINK_URI_MAX;
}

/* `host[:port]` at the start of `text`, `*port` left as it is without one; what follows, or NULL when it is neither. */
static const char *address_take(const char *text, char host[MQTT_LINK_URI_MAX], unsigned long *port)
{
    size_t length = strcspn(text, ":/");
    if (!length || length >= MQTT_LINK_URI_MAX) {
        return NULL;
    }
    memcpy(host, text, length);
    host[length] = '\0';
    text += length;
    if (*text != ':') {
        return text;
    }
    char *end;
    *port = strtoul(text + 1, &end, 10);
    return text[1] >= '0' && text[1] <= '9' ? end : NULL;
}

/* The path goes into the WebSocket upgrade's request line. */
static bool path_fits(const char *path)
{
    return path && path[0] == '/' && printable(path, "\"#?@");
}

/* TXT `tls=<host>:<port>`: the HTTPS address that leads to the same server; none when it does not read as one. */
static void secure_take(join_server_t *row, const char *address, const char *path)
{
    char host[MQTT_LINK_URI_MAX];
    unsigned long port = 0;
    const char *rest = address ? address_take(address, host, &port) : NULL;
    if (!rest || *rest || !path_fits(path) || !uri_make(row->secure, "wss", host, port, path)) {
        row->secure[0] = '\0';
    }
}

/* Integration 0.3.0 names its own MQTT broker; the servers since are WebSockets with a path. */
static bool address_make(char uri[MQTT_LINK_URI_MAX], const char *transport, const char *host, uint16_t port, const char *path)
{
    if (transport && !strcmp(transport, "mqtt")) {
        return uri_make(uri, transport, host, port, "");
    }
    return transport && (!strcmp(transport, "ws") || !strcmp(transport, "wss")) && path_fits(path) &&
           uri_make(uri, transport, host, port, path);
}

bool join_record_take(const join_text_t *texts, size_t count, const char *host, uint16_t port, join_server_t *row)
{
    const char *version = text_value(texts, count, "v"), *id = text_value(texts, count, "id");
    const char *name = text_value(texts, count, "name"), *transport = text_value(texts, count, "tr");
    const char *path = text_value(texts, count, "path"), *pair = text_value(texts, count, "pair");
    memset(row, 0, sizeof *row);
    if (!version || strcmp(version, "1") || !plain(id, sizeof row->id) || !name || !name[0] ||
        !address_make(row->uri, transport, host, port, path)) {
        return false;
    }
    if (join_secure(row->uri)) {
        strcpy(row->secure, row->uri);
    } else {
        secure_take(row, text_value(texts, count, "tls"), path);
    }
    strcpy(row->id, id);
    copy_cut(row->name, sizeof row->name, name);
    row->pairs = pair && !strcmp(pair, "2");
    return true;
}

static bool same_host(const char *one, const char *other)
{
    one = strstr(one, "://") + 3;
    other = strstr(other, "://") + 3;
    size_t length = strcspn(one, ":/");
    return length == strcspn(other, ":/") && !memcmp(one, other, length);
}

size_t join_rows_add(join_server_t *rows, size_t count, const join_server_t *row)
{
    size_t here = 0;
    for (size_t index = 0; index < count; index++) {
        if (!strcmp(rows[index].id, row->id) && !strcmp(rows[index].uri, row->uri)) {
            rows[index] = rows[index].pairs ? rows[index] : *row;   /* updated meanwhile */
            return count;
        }
        here += same_host(rows[index].uri, row->uri);
    }
    if (count < JOIN_SERVERS_MAX && here < JOIN_HOST_ROWS_MAX) {
        rows[count++] = *row;
    }
    return count;
}

/* What a person may type before the address: a browser's schemes and the panel's own. */
static const struct {
    const char *typed, *scheme;
    unsigned port;
} SCHEMES[] = {{"http://", "ws", 80}, {"https://", "wss", 443}, {"ws://", "ws", 80}, {"wss://", "wss", 443}};

bool join_typed_take(const char *typed, join_server_t *row)
{
    memset(row, 0, sizeof *row);
    const char *scheme = "ws";
    unsigned long port = 8123;
    bool page = true;   /* what follows the address is a page of Home Assistant's, not the panels' path */
    for (size_t index = 0; index < sizeof SCHEMES / sizeof SCHEMES[0]; index++) {
        if (!strncasecmp(typed, SCHEMES[index].typed, strlen(SCHEMES[index].typed))) {
            typed += strlen(SCHEMES[index].typed);
            scheme = SCHEMES[index].scheme;
            port = SCHEMES[index].port;
            page = SCHEMES[index].typed[0] == 'h';
            break;
        }
    }
    char host[MQTT_LINK_URI_MAX];
    const char *path = address_take(typed, host, &port);
    if (!path || (*path && *path != '/')) {
        return false;
    }
    path = page || !path[0] || !path[1] ? SERVER_PATH : path;
    if (!path_fits(path) || !uri_make(row->uri, scheme, host, port, path)) {
        return false;
    }
    copy_cut(row->name, sizeof row->name, host);
    row->pairs = true;
    return true;
}

/* @req UI-216 */
bool join_own_take(const char *typed, char uri[MQTT_LINK_URI_MAX])
{
    bool tls = !strncasecmp(typed, "mqtts://", 8);
    typed += tls ? 8 : !strncasecmp(typed, "mqtt://", 7) ? 7 : 0;
    char host[MQTT_LINK_URI_MAX];
    unsigned long port = tls ? 8883 : 1883;
    const char *rest = address_take(typed, host, &port);
    return rest && (!*rest || !strcmp(rest, "/")) && uri_make(uri, tls || port == 8883 ? "mqtts" : "mqtt", host, port, "");
}

void join_window_open(join_window_t *window, pair_random_t random_fill)
{
    uint32_t draw;
    do {
        random_fill(&draw, sizeof draw);
    } while (draw >= 4294000000u);   /* a multiple of 10^6: every code equally likely */
    snprintf(window->code, sizeof window->code, "%06u", (unsigned) (draw % 1000000u));
    uint8_t nonce[PAIR_NONCE];
    random_fill(nonce, sizeof nonce);
    HEX_ENCODE(nonce, sizeof nonce, window->nonce);
    window->tries = 0;
    window->round++;
}

static const char *const ADOPT_PATHS[] = {"/v", "/server", "/uri", "/login", "/password", "/tls"};
enum { ADOPT_VERSION, ADOPT_SERVER, ADOPT_URI, ADOPT_LOGIN, ADOPT_PASSWORD, ADOPT_TLS, ADOPT_PATH_COUNT };

static bool fits(const char *text, size_t room, bool required)
{
    return text ? strlen(text) < room && (text[0] || !required) : !required;
}

bool join_secure(const char *uri)
{
    return !strncmp(uri, "wss://", 6);
}

static bool check_reads(const char *tls)
{
    uint8_t pin[32];
    if (!strncmp(tls, "pin:", 4)) {
        return hex_decode_lowercase(tls + 4, strlen(tls + 4), pin, sizeof pin);
    }
    return !strncmp(tls, "name:", 5) && tls[5];
}

/* An address, and with wss:// how to check the certificate there, which plain ws:// has none of. */
static bool address_fits(const char *uri, const char *tls)
{
    if (!uri || !fits(uri, MQTT_LINK_URI_MAX, true)) {
        return false;
    }
    return join_secure(uri) ? tls && fits(tls, MQTT_LINK_CN_MAX, true) && check_reads(tls) : !strncmp(uri, "ws://", 5) && !tls;
}

/* The sealed body: v 2, this server, its address and a login that fit what mqtt-link keeps. */
static bool body_read(const char *json, size_t length, const char *server_id, join_login_t *login)
{
    json_pick_t *pick = json_pick_read(ADOPT_PATHS, ADOPT_PATH_COUNT, json, length);
    if (!pick) {
        return false;
    }
    const char *version = json_pick_first(pick, ADOPT_VERSION, JSON_STREAM_NUMBER);
    const char *server = json_pick_first(pick, ADOPT_SERVER, JSON_STREAM_STRING);
    const char *uri = json_pick_first(pick, ADOPT_URI, JSON_STREAM_STRING);
    const char *name = json_pick_first(pick, ADOPT_LOGIN, JSON_STREAM_STRING);
    const char *password = json_pick_first(pick, ADOPT_PASSWORD, JSON_STREAM_STRING);
    const char *tls = json_pick_first(pick, ADOPT_TLS, JSON_STREAM_STRING);
    bool usable = version && !strcmp(version, "2") && fits(server, sizeof login->server, true) &&
                  !strcmp(server, server_id) && address_fits(uri, tls) &&
                  fits(name, sizeof login->login, true) && fits(password, sizeof login->password, false);
    if (usable) {
        strcpy(login->server, server);
        strcpy(login->uri, uri);
        strcpy(login->tls, tls ? tls : "");
        strcpy(login->login, name);
        strcpy(login->password, password ? password : "");
    }
    if (password) {
        join_wipe((char *) password, strlen(password));
    }
    json_pick_close(pick);
    return usable;
}

#define BEGIN_NONCE 2                                     /* after "2." */
#define BEGIN_SHARE (BEGIN_NONCE + 2 * PAIR_NONCE + 1)
#define BEGIN_SERVER (BEGIN_SHARE + 2 * PAIR_SHARE + 1)

/* `2.<nonce>.<share>.<server id>` into `numbers` and `server`. */
static bool begin_read(const char *payload, size_t length, pair_exchange_t *numbers, char server[MQTT_LINK_ID_MAX])
{
    size_t server_length = length - BEGIN_SERVER;   /* the caller has seen more than BEGIN_SERVER bytes */
    if (payload[BEGIN_SHARE - 1] != '.' || payload[BEGIN_SERVER - 1] != '.' || server_length >= MQTT_LINK_ID_MAX ||
        !hex_decode_lowercase(payload + BEGIN_NONCE, 2 * PAIR_NONCE, numbers->server_nonce, PAIR_NONCE) ||
        !hex_decode_lowercase(payload + BEGIN_SHARE, 2 * PAIR_SHARE, numbers->server_share, PAIR_SHARE)) {
        return false;
    }
    memcpy(server, payload + BEGIN_SERVER, server_length);
    server[server_length] = '\0';
    return strlen(server) == server_length && plain(server, MQTT_LINK_ID_MAX);
}

/* The exchange failed: the code's last try draws a new one. */
static join_verdict_t refused(join_window_t *window, pair_random_t random_fill)
{
    if (window->tries < JOIN_TRIES) {
        return JOIN_WRONG;
    }
    join_window_open(window, random_fill);
    return JOIN_RENEWED;
}

static join_verdict_t begin(join_window_t *window, join_exchange_t *exchange, const char *panel_id, const char *server_id,
                            const char *payload, size_t length, char *reply, pair_random_t random_fill)
{
    char server[MQTT_LINK_ID_MAX];
    pair_exchange_t numbers = {.code = window->code, .panel = panel_id, .server = server};
    if (window->tries >= JOIN_TRIES || !begin_read(payload, length, &numbers, server) || (server_id[0] && strcmp(server, server_id)) ||
        !hex_decode_lowercase(window->nonce, 2 * PAIR_NONCE, numbers.panel_nonce, PAIR_NONCE)) {
        return JOIN_IGNORED;
    }
    window->tries++;
    uint8_t share[PAIR_SHARE];
    exchange->running = pair_answer(&numbers, random_fill, share, exchange->secret);
    if (!exchange->running) {
        join_wipe(exchange, sizeof *exchange);
        return refused(window, random_fill);
    }
    exchange->round = window->round;
    strcpy(exchange->server, server);
    strcpy(reply, "{\"y\":\"");
    hex_encode(share, sizeof share, reply + 6);
    strcat(reply, "\"}");
    return JOIN_ANSWERED;
}

/* `<tag>.<sealed>` opened with the exchange's secret: the login, the pairing key and this side's tag. */
static bool login_take(const join_exchange_t *exchange, const char *payload, size_t length, join_login_t *login, uint8_t confirm[PAIR_TAG])
{
    uint8_t tag[PAIR_TAG], key[PAIR_TAG], sealed[(JOIN_ADOPT_MAX - 2 * PAIR_TAG - 1) / 2];
    char body[sizeof sealed];
    size_t sealed_hex = length > 2 * PAIR_TAG + 1 ? length - 2 * PAIR_TAG - 1 : 0;
    bool good = sealed_hex && sealed_hex / 2 <= sizeof sealed && payload[2 * PAIR_TAG] == '.' &&
                hex_decode_lowercase(payload, 2 * PAIR_TAG, tag, sizeof tag) &&
                hex_decode_lowercase(payload + 2 * PAIR_TAG + 1, sealed_hex, sealed, sealed_hex / 2) &&
                pair_open(exchange->secret, tag, sealed, sealed_hex / 2, body, sizeof body);
    good = good && body_read(body, strlen(body), exchange->server, login) && pair_key(exchange->secret, key) &&
           pair_confirm(exchange->secret, confirm);
    if (good) {
        HEX_ENCODE(key, sizeof key, login->key);
    } else {
        join_wipe(login, sizeof *login);
    }
    join_wipe(body, sizeof body);
    join_wipe(key, sizeof key);
    return good;
}

join_verdict_t join_adopt_take(join_window_t *window, join_exchange_t *exchange, const char *panel_id, const char *server_id,
                               const char *payload, size_t length, join_login_t *login, char *reply, pair_random_t random_fill)
{
    memset(login, 0, sizeof *login);
    reply[0] = '\0';
    if (length > BEGIN_SERVER && !memcmp(payload, "2.", 2)) {
        return begin(window, exchange, panel_id, server_id, payload, length, reply, random_fill);
    }
    if (!exchange->running || exchange->round != window->round) {
        return JOIN_IGNORED;
    }
    uint8_t confirm[PAIR_TAG];
    bool good = login_take(exchange, payload, length, login, confirm);
    join_wipe(exchange, sizeof *exchange);
    if (!good) {
        strcpy(reply, "{\"ok\":false}");
        return refused(window, random_fill);
    }
    strcpy(reply, "{\"ok\":\"");
    hex_encode(confirm, sizeof confirm, reply + 7);
    strcat(reply, "\"}");
    return JOIN_ADOPTED;
}

bool join_same(const uint8_t one[32], const uint8_t other[32])
{
    volatile uint8_t differs = 0;
    for (size_t index = 0; index < 32; index++) {
        differs |= one[index] ^ other[index];
    }
    return !differs;
}

bool join_verify_matches(const char *key, const char *nonce, const char *server, const char *endpoint,
                         const char *answer, size_t length, char tls[MQTT_LINK_CN_MAX])
{
    char text[8 + JOIN_VERIFY_NONCE_HEX + 1 + MQTT_LINK_ID_MAX + MQTT_LINK_URI_MAX + MQTT_LINK_CN_MAX];
    uint8_t sent[PAIR_TAG], mine[PAIR_TAG];
    size_t mac_length = length < 2 * PAIR_TAG ? length : 2 * PAIR_TAG, tls_length = length - mac_length;
    if (tls_length > MQTT_LINK_CN_MAX || !hex_decode_lowercase(answer, mac_length, sent, sizeof sent)) {
        return false;
    }
    /* what follows the MAC is `.<tls>`, bound by it as it stands */
    int written = snprintf(text, sizeof text, "verify.%s.%s.%s%.*s", nonce, server, endpoint, (int) tls_length, answer + mac_length);
    if (written <= 0 || (size_t) written >= sizeof text ||
        !join_mac((const uint8_t *) key, strlen(key), text, (size_t) written, mine) || !join_same(mine, sent)) {
        return false;
    }
    snprintf(tls, MQTT_LINK_CN_MAX, "%.*s", tls_length ? (int) tls_length - 1 : 0, tls_length ? answer + mac_length + 1 : "");
    return !tls_length || check_reads(tls);
}
