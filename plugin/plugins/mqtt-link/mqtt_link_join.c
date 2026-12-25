/* @req PROV-2 @req SEC-36. The rows a browse found, the code window, the check of the server's signed answer and the
 * panel's signed reply. */
#include "mqtt_link_join.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hex_text.h"
#include "json_pick.h"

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

static bool uri_make(join_server_t *row, const char *scheme, const char *host, unsigned port, const char *path)
{
    if (!plain(host, sizeof row->uri) || !port || port > 65535) {
        return false;
    }
    int written = snprintf(row->uri, sizeof row->uri, "%s://%s:%u%s", scheme, host, port, path ? path : "");
    return written > 0 && (size_t) written < sizeof row->uri;
}

/* The path goes into the WebSocket upgrade's request line. */
static bool path_fits(const char *path)
{
    return path && path[0] == '/' && printable(path, "\"#?@");
}

bool join_record_take(const join_text_t *texts, size_t count, const char *host, uint16_t port, join_server_t *row)
{
    const char *version = text_value(texts, count, "v"), *id = text_value(texts, count, "id");
    const char *name = text_value(texts, count, "name"), *transport = text_value(texts, count, "tr");
    const char *path = text_value(texts, count, "path");
    memset(row, 0, sizeof *row);
    bool web = transport && !strcmp(transport, "ws");
    if (!version || strcmp(version, "1") || !plain(id, sizeof row->id) || !name || !name[0] ||
        !(web || (transport && !strcmp(transport, "mqtt"))) || (web && !path_fits(path)) ||
        !uri_make(row, transport, host, port, web ? path : NULL)) {
        return false;
    }
    strcpy(row->id, id);
    copy_cut(row->name, sizeof row->name, name);
    return true;
}

size_t join_rows_add(join_server_t *rows, size_t count, const join_server_t *row)
{
    for (size_t index = 0; index < count; index++) {
        if (!strcmp(rows[index].id, row->id) && !strcmp(rows[index].uri, row->uri)) {
            return count;
        }
    }
    if (count < JOIN_SERVERS_MAX) {
        rows[count++] = *row;
    }
    return count;
}

/* The scheme a typed address names (mqtt when it names none) and the text after it; NULL for another scheme. */
static const char *scheme_take(const char *typed, const char **scheme)
{
    *scheme = "mqtt";
    if (!strstr(typed, "://")) {
        return typed;
    }
    if (!strncmp(typed, "mqtt://", 7)) {
        return typed + 7;
    }
    *scheme = "ws";
    return strncmp(typed, "ws://", 5) ? NULL : typed + 5;
}

bool join_typed_take(const char *typed, join_server_t *row)
{
    memset(row, 0, sizeof *row);
    const char *scheme, *rest = scheme_take(typed, &scheme);
    char host[MQTT_LINK_URI_MAX];
    size_t host_length = rest ? strcspn(rest, ":/") : 0;
    if (!host_length || host_length >= sizeof host) {
        return false;
    }
    memcpy(host, rest, host_length);
    host[host_length] = '\0';
    const char *after = rest + host_length;
    unsigned long port = scheme[0] == 'w' ? 80 : 1883;
    if (*after == ':') {
        char *end;
        port = strtoul(after + 1, &end, 10);
        after = end == after + 1 ? "!" : end;   /* no digits: refused below */
    }
    const char *path = *after == '/' ? after : NULL;
    bool fits = scheme[0] == 'm' ? !path : path_fits(path);
    if ((*after && !path) || !fits || !uri_make(row, scheme, host, port, path)) {
        return false;
    }
    copy_cut(row->name, sizeof row->name, host);
    return true;
}

void join_window_open(join_window_t *window, uint32_t (*random_word)(void))
{
    uint32_t draw;
    do {
        draw = random_word();
    } while (draw >= 4294000000u);   /* a multiple of 10^6: every code equally likely */
    snprintf(window->code, sizeof window->code, "%06u", (unsigned) (draw % 1000000u));
    uint32_t high = random_word();   /* drawn before `low`: argument order would be unspecified */
    uint32_t low = random_word();
    snprintf(window->nonce, sizeof window->nonce, "%08x%08x", (unsigned) high, (unsigned) low);
    window->challenged = false;
}

static const char *const ADOPT_PATHS[] = {"/v", "/server", "/uri", "/login", "/password", "/key"};
enum { ADOPT_VERSION, ADOPT_SERVER, ADOPT_URI, ADOPT_LOGIN, ADOPT_PASSWORD, ADOPT_KEY, ADOPT_PATH_COUNT };

static bool fits(const char *text, size_t room, bool required)
{
    return text ? strlen(text) < room && (text[0] || !required) : !required;
}

static bool plain_uri(const char *uri, size_t room)
{
    return uri && (!strncmp(uri, "mqtt://", 7) || !strncmp(uri, "ws://", 5)) && fits(uri, room, true);
}

/* The signed body: v 1, this server, a plaintext broker address and a login that fit what mqtt-link keeps. */
static bool body_read(const char *json, size_t length, const char *server_id, join_login_t *login)
{
    uint8_t pairing[JOIN_KEY_HEX / 2];
    json_pick_t *pick = json_pick_read(ADOPT_PATHS, ADOPT_PATH_COUNT, json, length);
    if (!pick) {
        return false;
    }
    const char *version = json_pick_first(pick, ADOPT_VERSION, JSON_STREAM_NUMBER);
    const char *server = json_pick_first(pick, ADOPT_SERVER, JSON_STREAM_STRING);
    const char *uri = json_pick_first(pick, ADOPT_URI, JSON_STREAM_STRING);
    const char *name = json_pick_first(pick, ADOPT_LOGIN, JSON_STREAM_STRING);
    const char *password = json_pick_first(pick, ADOPT_PASSWORD, JSON_STREAM_STRING);
    const char *key = json_pick_first(pick, ADOPT_KEY, JSON_STREAM_STRING);
    bool usable = version && !strcmp(version, "1") && fits(server, sizeof login->server, true) &&
                  (!server_id[0] || !strcmp(server, server_id)) && plain_uri(uri, sizeof login->uri) &&
                  fits(name, sizeof login->login, true) && fits(password, sizeof login->password, false) &&
                  (!key || hex_decode_lowercase(key, strlen(key), pairing, sizeof pairing));   /* none: it is never sought */
    if (usable) {
        strcpy(login->server, server);   /* fits: equal to the row's id, or checked below */
        strcpy(login->uri, uri);
        strcpy(login->login, name);
        strcpy(login->password, password ? password : "");
        strcpy(login->key, key ? key : "");
    }
    json_pick_close(pick);
    return usable;
}

/* `<mac>.<json>` under the code over the nonce "." json: the login, or false. */
static bool login_take(const join_window_t *window, const char *server_id, const char *payload, size_t length,
                       join_login_t *login)
{
    uint8_t sent[32];
    if (length <= JOIN_MAC_HEX + 1 || length > JOIN_ADOPT_MAX || payload[JOIN_MAC_HEX] != '.' ||
        memchr(payload, '\0', length) || !hex_decode_lowercase(payload, JOIN_MAC_HEX, sent, sizeof sent)) {
        return false;   /* a NUL inside would end the signed text before the json does */
    }
    char json[JOIN_ADOPT_MAX];
    size_t json_length = length - JOIN_MAC_HEX - 1;
    memcpy(json, payload + JOIN_MAC_HEX + 1, json_length);
    json[json_length] = '\0';
    const char *parts[] = {window->nonce, json};
    return join_mac_verify(window->code, parts, 2, sent) && body_read(json, json_length, server_id, login);
}

join_verdict_t join_adopt_take(join_window_t *window, const char *server_id, const char *payload, size_t length,
                               join_login_t *login, char *reply, uint32_t (*random_word)(void))
{
    uint8_t mac[32];
    memset(login, 0, sizeof *login);
    reply[0] = '\0';
    bool challenge = length == 2 + JOIN_CHALLENGE_HEX && !memcmp(payload, "c.", 2) &&
                     hex_decode_lowercase(payload + 2, JOIN_CHALLENGE_HEX, mac, JOIN_CHALLENGE_HEX / 2);
    if (challenge && !window->challenged) {
        char challenge_text[JOIN_CHALLENGE_HEX + 1];
        memcpy(challenge_text, payload + 2, JOIN_CHALLENGE_HEX);
        challenge_text[JOIN_CHALLENGE_HEX] = '\0';
        const char *parts[] = {"proof", window->nonce, challenge_text};
        if (!join_mac(window->code, parts, 3, mac)) {
            return JOIN_IGNORED;
        }
        window->challenged = true;
        strcpy(reply, "{\"proof\":\"");
        hex_encode(mac, sizeof mac, reply + 10);
        strcat(reply, "\"}");
        return JOIN_CHALLENGED;
    }
    bool wrong = challenge || (length == 5 && !memcmp(payload, "wrong", 5));
    if (!wrong && login_take(window, server_id, payload, length, login)) {
        strcpy(reply, "{\"ok\":true}");
        return JOIN_ADOPTED;
    }
    memset(login, 0, sizeof *login);
    if (!wrong) {
        strcpy(reply, "{\"ok\":false}");
    }
    join_window_open(window, random_word);
    return JOIN_RENEWED;
}

bool join_verify_matches(const char *key, const char *nonce, const char *server, const char *endpoint,
                         const char *answer, size_t length)
{
    uint8_t sent[32];
    const char *parts[] = {"verify", nonce, server, endpoint};
    return hex_decode_lowercase(answer, length, sent, sizeof sent) && join_mac_verify(key, parts, 4, sent);
}
