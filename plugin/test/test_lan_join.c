/* @req PROV-2 @req SEC-36. mqtt-link's join core against the shared vectors and every refusal; run by test_lan_join.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <time.h>

#include "hex_text.h"
#include "json_pick.h"
#include "mqtt_link_join.h"
#include "mqtt_link_lan.h"
#include "psa/crypto.h"

static int s_checks, s_failures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        s_checks++;                                                          \
        if (!(condition)) {                                                  \
            s_failures++;                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);       \
        }                                                                    \
    } while (0)

static char s_reply[JOIN_REPLY_MAX];
static join_login_t s_login;
static uint8_t s_script[256];       /* what the scripted random numbers are, in turn; past them, a counter */
static size_t s_scripted, s_drawn;

static void random_fill(void *bytes, size_t count)
{
    static uint8_t counter;
    uint8_t *out = bytes;
    for (size_t index = 0; index < count; index++) {
        out[index] = s_drawn < s_scripted ? s_script[s_drawn++] : (uint8_t) (++counter * 151 + 7);
    }
}

static void script(const void *bytes, size_t count)
{
    s_scripted = s_drawn = 0;
    memcpy(s_script, bytes, count);
    s_scripted = count;
}

static void bytes_of(const char *hex, uint8_t *out, size_t count)
{
    CHECK(hex_decode_lowercase(hex, strlen(hex), out, count));
}

#define PANEL "fedcba9876543210fedcba9876543210"
#define SERVER "a1b2c3d4e5f60718"
#define MESSAGE "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://192.168.1.20:8123/api/lumilang/mqtt\"," \
                "\"login\":\"panel_a\",\"password\":\"p\"}"

/* A server that was told `code`, as the server's own code computes it. */
typedef struct {
    const char *code, *panel, *id;
    uint8_t session[32], scalar[32], share[32], secret[64];
    char begin[JOIN_ADOPT_MAX], login[JOIN_ADOPT_MAX];
} server_t;

static size_t part_put(uint8_t *text, size_t used, const void *part, size_t length)
{
    text[used] = (uint8_t) length;
    memcpy(text + used + 1, part, length);
    return used + 1 + length;
}

static void generator_make(const server_t *server, uint8_t point[32])
{
    uint8_t context[128];
    size_t used = part_put(context, 0, "lumilang-pair-2", 15);
    used = part_put(context, used, server->panel, strlen(server->panel));
    used = part_put(context, used, server->id, strlen(server->id));
    CHECK(pair_generator((const uint8_t *) server->code, 6, context, used, server->session, 32, point));
}

static server_t server_begin(const char *code, const char *panel, const char *id, const char *panel_nonce)
{
    server_t server = {.code = code, .panel = panel, .id = id};
    uint8_t point[32];
    char nonce[33], share[65];
    bytes_of(panel_nonce, server.session, 16);
    random_fill(server.session + 16, 16);
    random_fill(server.scalar, 32);
    generator_make(&server, point);
    CHECK(pair_multiply(server.scalar, point, server.share));
    hex_encode(server.session + 16, 16, nonce);
    hex_encode(server.share, 32, share);
    snprintf(server.begin, sizeof server.begin, "2.%s.%s.%s", nonce, share, id);
    return server;
}

static void server_login(server_t *server, const char *panel_reply, const char *message)
{
    uint8_t mine[32], shared[32], text[400], key[32], sealed[512], tag[32];
    char hex[65];
    snprintf(hex, sizeof hex, "%.64s", panel_reply + 6);   /* {"y":" */
    bytes_of(hex, mine, 32);
    CHECK(pair_multiply(server->scalar, mine, shared));
    size_t used = part_put(text, 0, "CPace255_ISK", 12), made;
    used = part_put(text, used, server->session, 32);
    used = part_put(text, used, shared, 32);
    used = part_put(text, used, server->share, 32);
    used = part_put(text, used, server->id, strlen(server->id));
    used = part_put(text, used, mine, 32);
    used = part_put(text, used, server->panel, strlen(server->panel));
    CHECK(psa_hash_compute(PSA_ALG_SHA_512, text, used, server->secret, 64, &made) == PSA_SUCCESS);
    CHECK(join_mac(server->secret, 64, "login", 5, key));
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_algorithm(&attributes, PSA_ALG_GCM);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    psa_key_id_t id;
    const uint8_t nonce[12] = {0};
    CHECK(psa_import_key(&attributes, key, 32, &id) == PSA_SUCCESS);
    CHECK(psa_aead_encrypt(id, PSA_ALG_GCM, nonce, 12, NULL, 0, (const uint8_t *) message, strlen(message), sealed, sizeof sealed,
                           &made) == PSA_SUCCESS);
    psa_destroy_key(id);
    CHECK(join_mac(server->secret, 64, "server-tag", 10, key) && join_mac(key, 32, sealed, made, tag));
    hex_encode(tag, 32, server->login);
    server->login[64] = '.';
    hex_encode(sealed, made, server->login + 65);
}

/* What the server checks before it adds the panel. */
static bool server_proved(const server_t *server, const char *reply)
{
    uint8_t key[32], tag[32];
    char expected[JOIN_REPLY_MAX] = "{\"ok\":\"";
    CHECK(join_mac(server->secret, 64, "panel", 5, key) && join_mac(key, 32, "ok", 2, tag));
    hex_encode(tag, 32, expected + 7);
    strcat(expected, "\"}");
    return !strcmp(reply, expected);
}

typedef struct {
    join_window_t window;
    join_exchange_t exchange;
} panel_t;

static panel_t panel_of(const char *code)
{
    panel_t panel = {0};
    join_window_open(&panel.window, random_fill);
    strcpy(panel.window.code, code);
    return panel;
}

static join_verdict_t take(panel_t *panel, const char *server_id, const char *payload)
{
    char exact[JOIN_ADOPT_MAX + 64];   /* no NUL behind the payload: a read past it is the sanitizer's */
    size_t length = strlen(payload);
    memset(exact, 'f', sizeof exact);
    memcpy(exact, payload, length);
    return join_adopt_take(&panel->window, &panel->exchange, PANEL, server_id, exact, length, &s_login, s_reply, random_fill);
}

/* A whole exchange with a server told `code`; the last verdict. */
static join_verdict_t join(panel_t *panel, const char *code, server_t *server)
{
    *server = server_begin(code, PANEL, SERVER, panel->window.nonce);
    CHECK(take(panel, SERVER, server->begin) == JOIN_ANSWERED);
    server_login(server, s_reply, MESSAGE);
    return take(panel, SERVER, server->login);
}

/* The draft's own values. */
static void draft_entry(const char *const *values)
{
    enum { PASSWORD, CONTEXT, SESSION, GENERATOR, SCALAR_A, SHARE_A, SCALAR_B, SHARE_B, SHARED };
    uint8_t password[8], context[24], session[16], want[32], scalar[32], point[32], made[32];
    bytes_of(values[PASSWORD], password, sizeof password);
    bytes_of(values[CONTEXT], context, sizeof context);
    bytes_of(values[SESSION], session, sizeof session);
    bytes_of(values[GENERATOR], want, 32);
    CHECK(pair_generator(password, sizeof password, context, sizeof context, session, sizeof session, point) && !memcmp(point, want, 32));
    static const int PRODUCTS[][3] = {{SCALAR_A, GENERATOR, SHARE_A}, {SCALAR_B, GENERATOR, SHARE_B}, {SCALAR_A, SHARE_B, SHARED},
                                      {SCALAR_B, SHARE_A, SHARED}};
    for (size_t index = 0; index < sizeof PRODUCTS / sizeof PRODUCTS[0]; index++) {
        bytes_of(values[PRODUCTS[index][0]], scalar, 32);
        bytes_of(values[PRODUCTS[index][1]], point, 32);
        bytes_of(values[PRODUCTS[index][2]], want, 32);
        CHECK(pair_multiply(scalar, point, made) && !memcmp(made, want, 32));
    }
}

/* A share both sides end on: no answer, one try gone. */
static void refused_share_entry(const char *const *values)
{
    char payload[JOIN_ADOPT_MAX];
    panel_t panel = panel_of("123456");
    snprintf(payload, sizeof payload, "2.%032d.%s." SERVER, 0, values[0]);
    CHECK(take(&panel, SERVER, payload) == JOIN_WRONG && !s_reply[0] && panel.window.tries == 1 && !panel.exchange.running);
}

/* A shared join: this side's messages and pairing key are the vector's, byte for byte. */
static void join_entry(const char *const *values)
{
    enum { CODE, PANEL_ID, SERVER_ID, PANEL_NONCE, PANEL_SCALAR, BEGIN, SHARE, BODY, LOGIN, CONFIRM, PAIRING };
    char expected[JOIN_REPLY_MAX];
    uint8_t scalar[32];
    for (int typed = 0; typed < 2; typed++) {
        const char *server_id = typed ? "" : values[SERVER_ID];
        panel_t panel = panel_of(values[CODE]);
        strcpy(panel.window.nonce, values[PANEL_NONCE]);
        bytes_of(values[PANEL_SCALAR], scalar, 32);
        script(scalar, 32);
        CHECK(join_adopt_take(&panel.window, &panel.exchange, values[PANEL_ID], server_id, values[BEGIN], strlen(values[BEGIN]), &s_login,
                              s_reply, random_fill) == JOIN_ANSWERED);
        snprintf(expected, sizeof expected, "{\"y\":\"%s\"}", values[SHARE]);
        CHECK(!strcmp(s_reply, expected));
        CHECK(join_adopt_take(&panel.window, &panel.exchange, values[PANEL_ID], server_id, values[LOGIN], strlen(values[LOGIN]), &s_login,
                              s_reply, random_fill) == JOIN_ADOPTED);
        snprintf(expected, sizeof expected, "{\"ok\":\"%s\"}", values[CONFIRM]);
        CHECK(!strcmp(s_reply, expected) && !strcmp(s_login.key, values[PAIRING]) && !strcmp(s_login.server, values[SERVER_ID]));
        CHECK(strstr(values[BODY], s_login.uri) && strstr(values[BODY], s_login.login) && strstr(values[BODY], s_login.password));
    }
}

/* One shared verify: the moved server's answer for the endpoint dialed matches, and the same answer for another does not. */
static void check_verify(const char *key, const char *nonce, const char *server, const char *endpoint, const char *answer)
{
    char tls[MQTT_LINK_CN_MAX] = "unset";
    const char *check = strchr(answer, '.');
    CHECK(join_verify_matches(key, nonce, server, endpoint, answer, strlen(answer), tls) && !strcmp(tls, check ? check + 1 : ""));
    CHECK(!join_verify_matches(key, nonce, server, "192.168.1.99:1883", answer, strlen(answer), tls));
    CHECK(!join_verify_matches(key, nonce, "another", endpoint, answer, strlen(answer), tls));
    CHECK(!join_verify_matches(key, nonce, server, endpoint, answer, strlen(answer) - 1, tls));
    CHECK(!check || !join_verify_matches(key, nonce, server, endpoint, answer, (size_t) (check - answer), tls));   /* TLS stripped off */
}

/* Every entry of one of the vector file's lists, its members in the order given; the number read. */
static size_t entries_read(const char *text, size_t length, const char *list, const char *const *members, size_t count,
                           void (*check)(const char *const *values))
{
    char paths[14][32];
    const char *path_list[14];
    snprintf(paths[0], sizeof paths[0], ".%s", list);
    snprintf(paths[1], sizeof paths[1], ".%s[]", list);
    for (size_t index = 0; index < count; index++) {
        snprintf(paths[index + 2], sizeof paths[index + 2], ".%s[].%s", list, members[index]);
    }
    for (size_t index = 0; index < count + 2; index++) {
        path_list[index] = paths[index];
    }
    json_pick_t *pick = json_pick_read(path_list, count + 2, text, length);
    CHECK(pick != NULL);
    size_t entries = 0;
    for (size_t index = 0; pick && index < json_pick_count(pick); index++) {
        if (json_pick_path(pick, index) != 1) {
            continue;
        }
        const char *values[12] = {0};
        bool complete = true;
        for (size_t member = 0; member < count; member++) {
            values[member] = json_pick_within(pick, index, member + 2, JSON_STREAM_STRING);
            complete = complete && values[member];
        }
        CHECK(complete);
        if (complete) {
            check(values);
        }
        entries++;
    }
    json_pick_close(pick);
    return entries;
}

static void verify_entry(const char *const *values)
{
    check_verify(values[0], values[1], values[2], values[3], values[4]);
}

static size_t file_read(const char *path, char *text, size_t room)
{
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    size_t length = file ? fread(text, 1, room - 1, file) : 0;
    text[length] = '\0';
    if (file) {
        fclose(file);
    }
    return length;
}

/* A list whose entries are plain strings: `paths` is the list's and its entries'. */
static size_t strings_read(const char *text, size_t length, const char *const *paths, void (*check)(const char *const *values))
{
    json_pick_t *pick = json_pick_read(paths, 2, text, length);
    CHECK(pick != NULL);
    size_t entries = 0;
    for (size_t index = 0; pick && index < json_pick_count(pick); index++) {
        const char *value = json_pick_text(pick, index);
        if (json_pick_path(pick, index) == 1) {
            check(&value);
            entries++;
        }
    }
    json_pick_close(pick);
    return entries;
}

static void check_vectors(const char *verify_path, const char *pair_path)
{
    static char text[16384];
    static const char *const VERIFY[] = {"key", "nonce", "server", "endpoint", "answer"};
    size_t length = file_read(verify_path, text, sizeof text);
    size_t verifies = entries_read(text, length, "verify", VERIFY, 5, verify_entry);
    static const char *const DRAFT[] = {".draft.password", ".draft.context", ".draft.session", ".draft.generator", ".draft.scalar_a",
                                        ".draft.share_a", ".draft.scalar_b", ".draft.share_b", ".draft.shared", ".draft"};
    static const char *const JOIN[] = {"code", "panel", "server", "panel_nonce", "panel_scalar", "begin", "panel_share", "body", "login",
                                       "confirm", "pairing_key"};
    length = file_read(pair_path, text, sizeof text);
    json_pick_t *pick = json_pick_read(DRAFT, 10, text, length);
    const char *draft[9];
    bool complete = pick != NULL;
    for (size_t index = 0; index < 9; index++) {
        draft[index] = pick ? json_pick_first(pick, index, JSON_STREAM_STRING) : NULL;
        complete = complete && draft[index];
    }
    CHECK(complete);
    if (complete) {
        draft_entry(draft);
    }
    json_pick_close(pick);
    static const char *const REFUSED[] = {".refused_shares", ".refused_shares[]"};
    size_t refused = strings_read(text, length, REFUSED, refused_share_entry);
    size_t joins = entries_read(text, length, "joins", JOIN, 11, join_entry);
    CHECK(verifies >= 3 && refused >= 14 && joins >= 3);
    printf("verify: %zu, refused shares: %zu, joins: %zu\n", verifies, refused, joins);
}

/* The right code joins, and both sides hold one pairing key, which a moved server later proves. */
static void check_right_code(void)
{
    panel_t panel = panel_of("004211");
    server_t server;
    CHECK(join(&panel, "004211", &server) == JOIN_ADOPTED && server_proved(&server, s_reply));
    CHECK(!strcmp(s_login.uri, "ws://192.168.1.20:8123/api/lumilang/mqtt") && !strcmp(s_login.login, "panel_a") &&
          !strcmp(s_login.password, "p") && !strcmp(s_login.server, SERVER));
    uint8_t key[32], answer[32];
    char hex[65], nonce[] = "00112233445566778899aabbccddeeff", text[200];
    CHECK(join_mac(server.secret, 64, "pairing", 7, key));
    hex_encode(key, 32, hex);
    CHECK(!strcmp(hex, s_login.key));
    snprintf(text, sizeof text, "verify.%s." SERVER ".192.168.1.21:8123", nonce);
    CHECK(join_mac((const uint8_t *) hex, 64, text, strlen(text), answer));
    hex_encode(answer, 32, hex);
    char tls[MQTT_LINK_CN_MAX];
    CHECK(join_verify_matches(s_login.key, nonce, SERVER, "192.168.1.21:8123", hex, 64, tls) && !tls[0]);
    char tagged[140];   /* the same proof for another certificate than the one it was made for */
    snprintf(tagged, sizeof tagged, "%s.name:example.org", hex);
    CHECK(!join_verify_matches(s_login.key, nonce, SERVER, "192.168.1.21:8123", tagged, strlen(tagged), tls));
    for (size_t index = 0; index < sizeof panel.exchange; index++) {
        CHECK(((const uint8_t *) &panel.exchange)[index] == 0);   /* wiped */
    }
}

/* Three tries a code, over every server together, each counted before the panel's share leaves; then a new code. */
static void check_tries(void)
{
    panel_t panel = panel_of("123456");
    char first_nonce[33];
    strcpy(first_nonce, panel.window.nonce);
    server_t server, right = server_begin("123456", PANEL, SERVER, first_nonce);
    CHECK(join(&panel, "123457", &server) == JOIN_WRONG && !strcmp(s_reply, "{\"ok\":false}") && !s_login.password[0]);
    CHECK(!strcmp(panel.window.code, "123456") && !strcmp(panel.window.nonce, first_nonce) && panel.window.tries == 1);
    server = server_begin("123458", PANEL, SERVER, first_nonce);   /* begins and leaves */
    CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED && panel.window.tries == 2);
    join_exchange_t other = {0};                                    /* another server, told a wrong code too */
    server = server_begin("123459", PANEL, "0f1e2d3c4b5a6978", first_nonce);
    CHECK(join_adopt_take(&panel.window, &other, PANEL, "0f1e2d3c4b5a6978", server.begin, strlen(server.begin), &s_login, s_reply,
                          random_fill) == JOIN_ANSWERED && panel.window.tries == 3);
    CHECK(take(&panel, SERVER, right.begin) == JOIN_IGNORED && !s_reply[0]);   /* none left, even for the right code */
    CHECK(join_adopt_take(&panel.window, &other, PANEL, "0f1e2d3c4b5a6978", right.begin, 8, &s_login, s_reply, random_fill)
          == JOIN_RENEWED);
    CHECK(strcmp(panel.window.nonce, first_nonce) && panel.window.tries == 0 && strlen(panel.window.code) == 6);
}

/* A new code answers nothing of an exchange begun under the old one, the right one included. */
static void check_new_window(void)
{
    panel_t panel = panel_of("123456");
    server_t server = server_begin("123456", PANEL, SERVER, panel.window.nonce);
    CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
    server_login(&server, s_reply, MESSAGE);
    join_window_open(&panel.window, random_fill);
    CHECK(take(&panel, SERVER, server.login) == JOIN_IGNORED && !s_reply[0] && !s_login.login[0]);
    const uint32_t biased[] = {4294000000u, 42};   /* the first is drawn again: it would favour the low codes */
    script(biased, sizeof biased);
    join_window_open(&panel.window, random_fill);
    CHECK(!strcmp(panel.window.code, "000042"));
}

/* What a server told a wrong code holds fits its own guess alone: for no other code does its share have a scalar it knows. */
static void check_one_guess(void)
{
    panel_t panel = panel_of("500000");
    server_t server = server_begin("499000", PANEL, SERVER, panel.window.nonce);
    CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
    CHECK(!strstr(s_reply, "500000"));
    int fits = 0;
    for (int number = 498000; number < 502000; number++) {
        char code[12];
        uint8_t point[32], share[32];
        snprintf(code, sizeof code, "%06d", number);
        server_t guess = server;
        guess.code = code;
        generator_make(&guess, point);
        CHECK(pair_multiply(server.scalar, point, share));
        fits += !memcmp(share, server.share, 32);
    }
    CHECK(fits == 1);
}

/* A message changed on the way, repeated, or bound to other ids ends the exchange. */
static void check_bindings(void)
{
    panel_t panel = panel_of("123456");
    server_t server;
    CHECK(join(&panel, "123456", &server) == JOIN_ADOPTED);
    CHECK(take(&panel, SERVER, server.login) == JOIN_IGNORED);   /* the same login again */
    CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED && take(&panel, SERVER, server.login) == JOIN_WRONG);   /* a recorded join */
    size_t last = strlen(server.login) - 1;
    for (size_t at = 0; at < 3; at++) {
        panel = panel_of("123456");
        server = server_begin("123456", PANEL, SERVER, panel.window.nonce);
        CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
        server_login(&server, s_reply, MESSAGE);
        size_t changed = at == 0 ? 0 : at == 1 ? 65 : last;
        server.login[changed] = server.login[changed] == '0' ? '1' : '0';
        CHECK(take(&panel, SERVER, server.login) == JOIN_WRONG && !s_login.login[0]);
    }
    panel = panel_of("123456");
    server = server_begin("123456", PANEL, "0f1e2d3c4b5a6978", panel.window.nonce);
    CHECK(take(&panel, SERVER, server.begin) == JOIN_IGNORED && !panel.window.tries);   /* not the server that was found */
    memcpy(server.begin + 100, SERVER, 16);                                            /* renamed on the way */
    CHECK(take(&panel, "", server.begin) == JOIN_ANSWERED);
    server_login(&server, s_reply, MESSAGE);
    CHECK(take(&panel, "", server.login) == JOIN_WRONG);
    panel = panel_of("123456");
    server = server_begin("123456", "00000000000000000000000000000000", SERVER, panel.window.nonce);   /* told another panel's id */
    CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
    server_login(&server, s_reply, MESSAGE);
    CHECK(take(&panel, SERVER, server.login) == JOIN_WRONG);
}

/* Nothing but a begin starts an exchange, and nothing the earlier exchange said is answered. */
static void check_other_messages(void)
{
    char long_id[JOIN_ADOPT_MAX], big[JOIN_ADOPT_MAX + 1];
    snprintf(long_id, sizeof long_id, "2.%032d.%064d.%040d", 0, 0, 0);
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    const char *const messages[] = {"", "2.", "wrong", "c.00112233445566778899aabbccddeeff", long_id, big,
        "2.00112233445566778899AABBCCDDEEFF.0900000000000000000000000000000000000000000000000000000000000000." SERVER,
        "2.00112233445566778899aabbccddeeff.0900000000000000000000000000000000000000000000000000000000000000.a/b",
        "2.00112233445566778899aabbccddeeff.0900000000000000000000000000000000000000000000000000000000000000."};
    panel_t panel = panel_of("123456");
    for (size_t index = 0; index < sizeof messages / sizeof messages[0]; index++) {
        CHECK(take(&panel, "", messages[index]) == JOIN_IGNORED && !s_reply[0] && !panel.window.tries);
    }
    for (size_t index = 0; index < 6; index++) {   /* in place of the login, each ends the exchange */
        panel = panel_of("123456");
        server_t server = server_begin("123456", PANEL, SERVER, panel.window.nonce);
        CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
        join_verdict_t verdict = take(&panel, SERVER, messages[index]);
        CHECK(verdict == (messages[index] == long_id ? JOIN_IGNORED : JOIN_WRONG) && !s_login.login[0]);
    }
}

/* A right code with a body the panel cannot keep is no login. */
static void check_bodies(void)
{
    static const char *const refused[] = {
        "{\"v\":1,\"server\":\"" SERVER "\",\"uri\":\"ws://h:1883/p\",\"login\":\"a\",\"password\":\"p\"}",
        "{\"v\":2,\"server\":\"another\",\"uri\":\"ws://h:1883/p\",\"login\":\"a\",\"password\":\"p\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"http://h\",\"login\":\"a\",\"password\":\"p\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://h:1883/p\",\"login\":\"\",\"password\":\"p\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://h:1883/p\",\"login\":\"0123456789abcdef0123456789abcdef\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://h:1883/p\",\"login\":\"a\"",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"mqtt://h:1883\",\"login\":\"a\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"wss://h:443/p\",\"login\":\"a\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"wss://h:443/p\",\"login\":\"a\",\"tls\":\"none\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"wss://h:443/p\",\"login\":\"a\",\"tls\":\"pin:0123\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"wss://h:443/p\",\"login\":\"a\",\"tls\":\"name:\"}",
        "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://h:80/p\",\"login\":\"a\",\"tls\":\"name:h\"}",
        "not json",
    };
    for (size_t index = 0; index <= sizeof refused / sizeof refused[0]; index++) {
        bool usable = index == sizeof refused / sizeof refused[0];
        panel_t panel = panel_of("123456");
        server_t server = server_begin("123456", PANEL, SERVER, panel.window.nonce);
        CHECK(take(&panel, "", server.begin) == JOIN_ANSWERED);
        server_login(&server, s_reply, usable ? "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"ws://h:1883/p\",\"login\":\"a\"}" : refused[index]);
        CHECK(take(&panel, "", server.login) == (usable ? JOIN_ADOPTED : JOIN_WRONG) && !s_login.password[0]);   /* a password may be absent */
    }
}

/* An HTTPS address comes with how its certificate is checked. */
static void check_secure_body(void)
{
    static const char *const checks[] = {"name:home.example.org", "pin:" "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"};
    for (size_t index = 0; index < 2; index++) {
        char message[300];
        snprintf(message, sizeof message, "{\"v\":2,\"server\":\"" SERVER "\",\"uri\":\"wss://home.example.org:443/p\",\"login\":\"a\","
                 "\"password\":\"p\",\"tls\":\"%s\"}", checks[index]);
        panel_t panel = panel_of("123456");
        server_t server = server_begin("123456", PANEL, SERVER, panel.window.nonce);
        CHECK(take(&panel, SERVER, server.begin) == JOIN_ANSWERED);
        server_login(&server, s_reply, message);
        CHECK(take(&panel, SERVER, server.login) == JOIN_ADOPTED && !strcmp(s_login.tls, checks[index]) &&
              !strcmp(s_login.uri, "wss://home.example.org:443/p"));
    }
}

static void check_records(void)
{
    join_server_t row;
    join_text_t good[] = {{"v", "1"}, {"id", "a1b2"}, {"name", "Home"}, {"tr", "ws"}, {"path", "/p"}};
    CHECK(join_record_take(good, 5, "192.168.1.20", 1883, &row));
    CHECK(!strcmp(row.uri, "ws://192.168.1.20:1883/p") && !strcmp(row.id, "a1b2") && !strcmp(row.name, "Home"));
    join_text_t websocket[] = {{"v", "1"}, {"id", "a1b2"}, {"name", "Home"}, {"tr", "ws"}, {"path", "/api/lumilang/mqtt"}};
    CHECK(join_record_take(websocket, 5, "10.0.0.2", 8123, &row) && !strcmp(row.uri, "ws://10.0.0.2:8123/api/lumilang/mqtt"));
    CHECK(!row.pairs);   /* a server without `pair` is listed, not offered the code */
    CHECK(!row.secure[0]);
    join_text_t pairs[] = {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}, {"pair", "2"}};
    CHECK(join_record_take(pairs, 6, "h", 1883, &row) && row.pairs);
    pairs[5].value = "3";
    CHECK(join_record_take(pairs, 6, "h", 1883, &row) && !row.pairs);
    join_text_t both[] = {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}, {"tls", "ha.example.org:443"}};
    CHECK(join_record_take(both, 6, "h", 8123, &row) && !strcmp(row.uri, "ws://h:8123/p") && !strcmp(row.secure, "wss://ha.example.org:443/p"));
    static const char *const no_address[] = {"", "h", "h:", "h:0", "h:70000", "h:443/x", "a b:443", ":443", "h:-1", NULL};
    for (size_t index = 0; index < sizeof no_address / sizeof no_address[0]; index++) {
        both[5].value = no_address[index];
        CHECK(join_record_take(both, 6, "h", 8123, &row) && !row.secure[0]);   /* the plain address stands without it */
    }
    join_text_t broker[] = {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "mqtt"}, {"tls", "h:443"}};   /* as integration 0.3.0 announces its broker */
    CHECK(join_record_take(broker, 4, "h", 1883, &row) && !strcmp(row.uri, "mqtt://h:1883") && !row.secure[0]);
    CHECK(!row.pairs);   /* listed, so the panel says Home Assistant needs an update */
    CHECK(join_record_take(broker, 5, "h", 1883, &row) && !row.secure[0]);   /* an HTTPS address without a path is none */
    both[3].value = "wss";
    CHECK(join_record_take(both, 6, "h", 8123, &row) && !strcmp(row.uri, "wss://h:8123/p") && !strcmp(row.secure, row.uri));
}

static void check_records_refused(void)
{
    join_server_t row;
    join_text_t good[] = {{"v", "1"}, {"id", "a1b2"}, {"name", "Home"}, {"tr", "ws"}, {"path", "/p"}};
    join_text_t skipped[][5] = {
        {{"v", "2"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}},
        {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "http"}},
        {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}},
        {{"v", "1"}, {"id", "a/b"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}},
        {{"v", "1"}, {"id", "a"}, {"name", ""}, {"tr", "ws"}, {"path", "/p"}},
        {{"v", NULL}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}},
    };
    for (size_t index = 0; index < sizeof skipped / sizeof skipped[0]; index++) {
        CHECK(!join_record_take(skipped[index], 5, "192.168.1.20", 1883, &row));
    }
    CHECK(!join_record_take(good, 5, "bad host", 1883, &row));
    CHECK(!join_record_take(good, 5, "192.168.1.20", 0, &row));
    char name[80];
    memset(name, 'a', sizeof name);
    memcpy(name + JOIN_NAME_MAX - 2, "\xc3\xa4", 2);   /* an a-umlaut across the cut */
    name[sizeof name - 1] = '\0';
    join_text_t long_name[] = {{"v", "1"}, {"id", "a"}, {"name", name}, {"tr", "ws"}, {"path", "/p"}};
    CHECK(join_record_take(long_name, 5, "h", 1883, &row) && strlen(row.name) == JOIN_NAME_MAX - 2);
    join_text_t quoted[] = {{"v", "1"}, {"id", "a"}, {"name", "My \"Home\\\n"}, {"tr", "ws"}, {"path", "/p"}};
    CHECK(join_record_take(quoted, 5, "h", 1883, &row) && !strcmp(row.name, "My ?Home??"));   /* JSON-safe */
}

static void check_rows(void)
{
    join_text_t text[] = {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}, {"path", "/p"}};
    join_server_t row, rows[JOIN_SERVERS_MAX];
    CHECK(join_record_take(text, 5, "h", 1883, &row));
    size_t count = 0;
    for (int index = 0; index < 12; index++) {
        join_server_t next = row;
        snprintf(next.id, sizeof next.id, "id%d", index % 10);
        snprintf(next.uri, sizeof next.uri, "ws://192.168.1.%d:1883/p", 20 + index % 10);
        count = join_rows_add(rows, count, &next);
    }
    CHECK(count == JOIN_SERVERS_MAX);
    count = join_rows_add(rows, 1, &rows[0]);
    CHECK(count == 1);   /* one row per id and address */
    join_server_t other = rows[0];
    strcpy(other.uri, "ws://192.168.1.66:1883/p");
    CHECK(join_rows_add(rows, 1, &other) == 2);   /* a second address under one id is listed, not hidden */
    rows[0].pairs = false;
    other = rows[0];
    other.pairs = true;
    CHECK(join_rows_add(rows, 1, &other) == 1 && rows[0].pairs);   /* updated since */
    other.pairs = false;
    CHECK(join_rows_add(rows, 1, &other) == 1 && rows[0].pairs);   /* and no answer takes that back */
    for (int index = 0; index < 6; index++) {
        other = rows[0];
        snprintf(other.id, sizeof other.id, "more%d", index);
        snprintf(other.uri, sizeof other.uri, "ws://192.168.1.99:%d/p", 1000 + index);
        count = join_rows_add(rows, count, &other);
    }
    CHECK(count == 1 + JOIN_HOST_ROWS_MAX);   /* one host fills no list */
}

static void check_typed(void)
{
    static const char *const good[][2] = {
        {"192.168.1.20", "ws://192.168.1.20:8123/api/lumilang/mqtt"},
        {"ha.local:80", "ws://ha.local:80/api/lumilang/mqtt"},
        {"192.168.1.20:8123/", "ws://192.168.1.20:8123/api/lumilang/mqtt"},
        {"http://ha.local:8123", "ws://ha.local:8123/api/lumilang/mqtt"},
        {"http://ha.local", "ws://ha.local:80/api/lumilang/mqtt"},
        {"HTTPS://Home.example.org", "wss://Home.example.org:443/api/lumilang/mqtt"},
        {"https://h:8123/lovelace/0?kiosk#top", "wss://h:8123/api/lumilang/mqtt"},   /* copied from a browser */
        {"ws://ha:8123/api/lumilang/mqtt", "ws://ha:8123/api/lumilang/mqtt"},
        {"wss://h/other", "wss://h:443/other"},
        {"ws://h", "ws://h:80/api/lumilang/mqtt"},
    };
    join_server_t row;
    for (size_t index = 0; index < sizeof good / sizeof good[0]; index++) {
        CHECK(join_typed_take(good[index][0], &row) && !strcmp(row.uri, good[index][1]) && !row.id[0] && row.pairs);
    }
    static const char *const refused[] = {"", "mqtts://h", "mqtt://h", "ftp://h", "h:", "h:99999", "h:0", "h:12x", "h:+1", "http://", "https://:443",
                                          "a b", "user@h", "h?x", "ws://h:80/a b", "ws://h:80/a\r\nX: y", "ws://h:80/\x7f", "ws://h:80/\xc3\xa4"};
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        CHECK(!join_typed_take(refused[index], &row));
    }
}

uint32_t esp_random(void)
{
    return (uint32_t) rand();
}

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t) now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* One DNS record into `packet` at `used`: owner bytes as given (labels or a pointer), type, class IN, TTL 120. */
static size_t record_put(uint8_t *packet, size_t used, const char *owner, size_t owner_length, uint16_t type,
                         const void *data, uint16_t data_length)
{
    memcpy(packet + used, owner, owner_length);
    used += owner_length;
    const uint8_t fixed[10] = {type >> 8, type & 0xFF, 0, 1, 0, 0, 0, 120, data_length >> 8, data_length & 0xFF};
    memcpy(packet + used, fixed, sizeof fixed);
    memcpy(packet + used + 10, data, data_length);
    return used + 10 + data_length;
}

#define SERVICE_LABELS "\x09_lumilang\x04_tcp\x05local"
#define INSTANCE_LABELS "\x04Home" SERVICE_LABELS

/* An answer as a server sends it: the PTR, then SRV, TXT and A, the SRV's owner a pointer into the PTR's data. */
static size_t answer_make(uint8_t *packet, uint16_t query_id, const char *text, size_t text_length)
{
    memset(packet, 0, 12);
    packet[0] = query_id >> 8;
    packet[1] = query_id & 0xFF;
    packet[2] = 0x84;
    packet[7] = 1;
    packet[11] = 3;
    size_t used = record_put(packet, 12, SERVICE_LABELS "\0", sizeof SERVICE_LABELS, 12, INSTANCE_LABELS "\0",
                             sizeof INSTANCE_LABELS);
    const char pointer[2] = {(char) 0xC0, 12 + sizeof SERVICE_LABELS + 10};
    const uint8_t service_data[] = {0, 0, 0, 0, 0x07, 0x5B, 2, 'h', 'a', 5, 'l', 'o', 'c', 'a', 'l', 0};
    used = record_put(packet, used, pointer, 2, 33, service_data, sizeof service_data);
    used = record_put(packet, used, pointer, 2, 16, text, (uint16_t) text_length);
    const uint8_t address[] = {192, 168, 1, 20};
    return record_put(packet, used, "\x02ha\x05local\0", 10, 1, address, 4);
}

#define GOOD_TEXT "\x03v=1\x07id=a1b2\x09name=Home\x05tr=ws\x07path=/p"

static void check_answers(void)
{
    uint8_t packet[512], copy[512];
    join_server_t row;
    size_t length = answer_make(packet, 0x1234, GOOD_TEXT, sizeof GOOD_TEXT - 1);
    memcpy(copy, packet, length);
    CHECK(!lan_answer_take(copy, length, 0x4321, "192.168.1.20", &row));   /* another question's answer */
    memcpy(copy, packet, length);
    CHECK(lan_answer_take(copy, length, 0x1234, "192.168.1.20", &row) && !strcmp(row.uri, "ws://192.168.1.20:1883/p") &&
          !strcmp(row.name, "Home") && !strcmp(row.id, "a1b2"));   /* the port from the SRV, the address from the sender */
    for (size_t cut = 0; cut < length; cut++) {   /* every truncation is read without a fault, and none is a server */
        memcpy(copy, packet, length);
        CHECK(!lan_answer_take(copy, cut, 0x1234, "192.168.1.20", &row));
    }
    copy[2] = 0;   /* a question, not an answer */
    memcpy(copy + 3, packet + 3, length - 3);
    CHECK(!lan_answer_take(copy, length, 0x1234, "192.168.1.20", &row));
    static const char no_version[] = "\x07id=a1b2\x09name=Home\x05tr=ws\x07path=/p";
    length = answer_make(packet, 0x1234, no_version, sizeof no_version - 1);
    CHECK(!lan_answer_take(packet, length, 0x1234, "192.168.1.20", &row));
    static const char many[] = "\x03g=1\x03h=1\x03i=1\x03j=1\x03k=1\x03m=1\x03n=1\x03o=1\x03v=1\x07id=a1b2\x09name=Home\x05tr=ws\x07path=/p";
    length = answer_make(packet, 0x1234, many, sizeof many - 1);
    CHECK(lan_answer_take(packet, length, 0x1234, "192.168.1.20", &row));   /* eight other keys first hide nothing */
    static const char overrun[] = "\x03v=1\x07id=a1b2\x09name=Home\x30tr=ws";   /* a string longer than the record */
    length = answer_make(packet, 0x1234, overrun, sizeof overrun - 1);
    CHECK(!lan_answer_take(packet, length, 0x1234, "192.168.1.20", &row));
}

/* The real browse against the runner's responder on loopback (MQTT_LINK_MDNS_ADDRESS moved there). */
static void check_browse(void)
{
    join_server_t rows[JOIN_SERVERS_MAX];
    int64_t start = esp_timer_get_time();
    size_t count = lan_browse(rows);
    int64_t took_ms = (esp_timer_get_time() - start) / 1000;
    printf("browse: %zu row(s) in %lld ms\n", count, (long long) took_ms);
    CHECK(count == 1 && !strcmp(rows[0].uri, "ws://127.0.0.1:1883/p") && rows[0].pairs &&
          !strcmp(rows[0].secure, "wss://ha.example.org:443/p"));   /* the address it answered from */
    CHECK(took_ms < JOIN_BROWSE_MS);   /* a complete answer ends the browse before its limit */
}

/* mqtt_link_mac.c against PSA's HMAC: keys shorter than, as long as and longer than a SHA-256 block. */
int main(int argument_count, char **arguments)
{
    if (argument_count < 3 || psa_crypto_init() != PSA_SUCCESS) {
        printf("FAIL psa_crypto_init\n");
        return 1;
    }
    check_vectors(arguments[1], arguments[2]);
    check_right_code();
    check_tries();
    check_new_window();
    check_one_guess();
    check_bindings();
    check_other_messages();
    check_bodies();
    check_secure_body();
    check_records();
    check_records_refused();
    check_rows();
    check_typed();
    check_answers();
    if (argument_count > 3 && !strcmp(arguments[3], "--browse")) {
        check_browse();
    }
    printf("%d checks, %d failures\n", s_checks, s_failures);
    return s_failures != 0;
}
