/* @req PROV-2 @req SEC-36. mqtt-link's join core against the shared vectors and every refusal; run by test_lan_join.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <time.h>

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
static uint32_t s_words[8];
static size_t s_word_next;

static uint32_t scripted_word(void)
{
    return s_words[s_word_next++ % 8];
}

static void hex_write(const uint8_t *bytes, size_t count, char *out)
{
    for (size_t index = 0; index < count; index++) {
        sprintf(out + 2 * index, "%02x", bytes[index]);
    }
}

/* PSA's own HMAC-SHA256, the reference mqtt_link_mac.c is held to. */
static void reference_mac(const char *key, size_t key_length, const char *text, size_t length, uint8_t mac[32])
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
    psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_key_id_t key_id;
    size_t mac_length = 0;
    if (psa_import_key(&attributes, (const uint8_t *) key, key_length, &key_id) != PSA_SUCCESS ||
        psa_mac_compute(key_id, PSA_ALG_HMAC(PSA_ALG_SHA_256), (const uint8_t *) text, length, mac, 32, &mac_length) !=
            PSA_SUCCESS) {
        printf("FAIL the test could not sign\n");
        exit(1);
    }
    psa_destroy_key(key_id);
}

/* "<mac>.<message>" signed under `key` over `nonce` "." `message`, as a server sends it. */
static size_t sign(const char *key, const char *nonce, const char *message, char *out)
{
    char signed_text[1024];
    snprintf(signed_text, sizeof signed_text, "%s.%s", nonce, message);
    uint8_t mac[32];
    reference_mac(key, strlen(key), signed_text, strlen(signed_text), mac);
    hex_write(mac, 32, out);
    out[64] = '.';
    strcpy(out + 65, message);
    return strlen(out);
}

static join_window_t window_of(const char *code, const char *nonce)
{
    join_window_t window = {0};
    strcpy(window.code, code);
    strcpy(window.nonce, nonce);
    return window;
}

/* One shared dn/adopt vector: this side signs it alike, keeps its login, and refuses it under another code. */
static void check_vector(const char *code, const char *nonce, const char *message, const char *mac)
{
    char payload[JOIN_ADOPT_MAX + 1], mine[JOIN_ADOPT_MAX + 1], reply[JOIN_REPLY_MAX];
    snprintf(payload, sizeof payload, "%s.%s", mac, message);
    sign(code, nonce, message, mine);
    CHECK(!strcmp(mine, payload));   /* this side's HMAC is the vector's */
    join_window_t window = window_of(code, nonce);
    join_login_t login;
    CHECK(join_adopt_take(&window, "", payload, strlen(payload), &login, reply, scripted_word) == JOIN_ADOPTED);
    CHECK(strstr(message, login.uri) && strstr(message, login.login) && strstr(message, login.password) &&
          strstr(message, login.server) && !strcmp(reply, "{\"ok\":true}"));
    window = window_of(code[0] == '9' ? "123456" : "987650", nonce);
    CHECK(join_adopt_take(&window, "", payload, strlen(payload), &login, reply, scripted_word) == JOIN_RENEWED);
    CHECK(!login.login[0] && !login.password[0] && !strcmp(reply, "{\"ok\":false}"));
}

/* One shared proof: the panel answers the server's challenge for a typed code with this MAC, and never names the code. */
static void check_proof(const char *code, const char *nonce, const char *challenge, const char *proof)
{
    char payload[64], reply[JOIN_REPLY_MAX], expected[JOIN_REPLY_MAX];
    join_window_t window = window_of(code, nonce);
    join_login_t login;
    snprintf(payload, sizeof payload, "c.%s", challenge);
    snprintf(expected, sizeof expected, "{\"proof\":\"%s\"}", proof);
    CHECK(join_adopt_take(&window, "", payload, strlen(payload), &login, reply, scripted_word) == JOIN_CHALLENGED);
    CHECK(!strcmp(reply, expected) && !strstr(reply, code) && window.challenged);
}

/* One shared verify: the moved server's answer for the endpoint dialed matches, and the same answer for another does not. */
static void check_verify(const char *key, const char *nonce, const char *server, const char *endpoint, const char *answer)
{
    CHECK(join_verify_matches(key, nonce, server, endpoint, answer, strlen(answer)));
    CHECK(!join_verify_matches(key, nonce, server, "192.168.1.99:1883", answer, strlen(answer)));
    CHECK(!join_verify_matches(key, nonce, "another", endpoint, answer, strlen(answer)));
    CHECK(!join_verify_matches(key, nonce, server, endpoint, answer, strlen(answer) - 1));
}

/* Every entry of one of the vector file's lists, its members in the order given; the number read. */
static size_t entries_read(const char *text, size_t length, const char *list, const char *const *members, size_t count,
                           void (*check)(const char *const *values))
{
    char paths[8][32];
    const char *path_list[8];
    snprintf(paths[0], sizeof paths[0], "/%s", list);
    snprintf(paths[1], sizeof paths[1], "/%s/^", list);
    for (size_t index = 0; index < count; index++) {
        snprintf(paths[index + 2], sizeof paths[index + 2], "/%s/^/%s", list, members[index]);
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
        const char *values[7] = {0};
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

static void vector_entry(const char *const *values)
{
    check_vector(values[0], values[1], values[2], values[3]);
}

static void proof_entry(const char *const *values)
{
    check_proof(values[0], values[1], values[2], values[3]);
}

static void verify_entry(const char *const *values)
{
    check_verify(values[0], values[1], values[2], values[3], values[4]);
}

static void check_vectors(const char *path)
{
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    if (!file) {
        return;
    }
    static char text[16384];
    size_t length = fread(text, 1, sizeof text - 1, file);
    fclose(file);
    text[length] = '\0';
    static const char *const VECTOR[] = {"code", "nonce", "message", "mac"};
    static const char *const PROOF[] = {"code", "nonce", "challenge", "proof"};
    static const char *const VERIFY[] = {"key", "nonce", "server", "endpoint", "answer"};
    size_t vectors = entries_read(text, length, "vectors", VECTOR, 4, vector_entry);
    size_t proofs = entries_read(text, length, "proofs", PROOF, 4, proof_entry);
    size_t verifies = entries_read(text, length, "verify", VERIFY, 5, verify_entry);
    CHECK(vectors >= 3 && proofs >= 3 && verifies >= 3);
    printf("vectors: %zu, proofs: %zu, verify: %zu\n", vectors, proofs, verifies);
}

#define MESSAGE "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://192.168.1.20:1883\",\"login\":\"panel_a\",\"password\":\"p\"}"

static void check_adopt(void)
{
    char payload[1200];
    join_login_t login;
    join_window_t window = window_of("123456", "0011223344556677");
    size_t length = sign("123456", "0011223344556677", MESSAGE, payload);
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_ADOPTED);
    CHECK(!strcmp(login.uri, "mqtt://192.168.1.20:1883") && !strcmp(login.login, "panel_a") && !strcmp(login.password, "p"));
    CHECK(join_adopt_take(&window, "s2", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);   /* another server's */
    window = window_of("123456", "1011223344556677");   /* the nonce of another window */
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    window = window_of("123456", "0011223344556677");
    payload[0] = payload[0] == 'a' ? 'b' : 'a';
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    payload[0] = payload[0] == 'a' ? 'b' : 'a';
    payload[1] = (char) (payload[1] >= 'a' ? payload[1] - 32 : payload[1]);   /* capitals are not the MAC's hex */
    if (payload[1] >= 'A' && payload[1] <= 'F') {
        CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    }
    static const char *const refused[] = {
        "{\"v\":2,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"a\",\"password\":\"p\"}",
        "{\"v\":1,\"server\":\"s1\",\"uri\":\"http://h\",\"login\":\"a\",\"password\":\"p\"}",
        "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"\",\"password\":\"p\"}",
        "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"0123456789abcdef0123456789abcdef\"}",
        "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"a\"",
        "not json",
    };
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        window = window_of("123456", "0011223344556677");
        length = sign("123456", "0011223344556677", refused[index], payload);
        CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    }
    window = window_of("123456", "0011223344556677");
    length = sign("123456", "0011223344556677",
                  "{\"v\":1,\"server\":\"s1\",\"uri\":\"ws://h:8123/api/lumilang/mqtt\",\"login\":\"a\"}", payload);
    CHECK(join_adopt_take(&window, "", payload, length, &login, s_reply, scripted_word) == JOIN_ADOPTED);
    CHECK(!strcmp(login.password, ""));   /* a password may be absent */
    CHECK(join_adopt_take(&window, "", payload, JOIN_MAC_HEX, &login, s_reply, scripted_word) == JOIN_RENEWED);
    char long_payload[JOIN_ADOPT_MAX + 64];
    memset(long_payload, 'a', sizeof long_payload);
    long_payload[JOIN_MAC_HEX] = '.';
    CHECK(join_adopt_take(&window, "", long_payload, sizeof long_payload, &login, s_reply, scripted_word) != JOIN_ADOPTED);
}

/* One proof per code: the window's first challenge is answered, a second draws a new code and nonce and gets nothing,
 * and so do `wrong` and a refused login; the new window proves its own code. */
static void check_one_proof(void)
{
    char payload[1200];
    join_login_t login;
    join_window_t window = window_of("123456", "0011223344556677");
    s_words[0] = 4294000000u;   /* refused: it would bias the low codes */
    s_words[1] = 42;
    s_words[2] = 0xdeadbeef;
    s_words[3] = 0x01020304;
    s_word_next = 0;
    const char *challenge = "c.00112233445566778899aabbccddeeff";
    CHECK(join_adopt_take(&window, "s1", challenge, strlen(challenge), &login, s_reply, scripted_word) == JOIN_CHALLENGED);
    CHECK(join_adopt_take(&window, "s1", challenge, strlen(challenge), &login, s_reply, scripted_word) == JOIN_RENEWED);
    CHECK(!s_reply[0] && !window.challenged && !strcmp(window.code, "000042") && !strcmp(window.nonce, "deadbeef01020304"));
    CHECK(join_adopt_take(&window, "s1", challenge, strlen(challenge), &login, s_reply, scripted_word) == JOIN_CHALLENGED);
    size_t length = sign("000042", "deadbeef01020304", MESSAGE, payload);
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_ADOPTED);
    s_word_next = 1;
    length = sign("111111", "0011223344556677", MESSAGE, payload);
    window = window_of("123456", "0011223344556677");
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    CHECK(!strcmp(s_reply, "{\"ok\":false}") && !strcmp(window.code, "000042"));
}

static void check_records(void)
{
    join_server_t row;
    join_text_t good[] = {{"v", "1"}, {"id", "a1b2"}, {"name", "Home"}, {"tr", "mqtt"}};
    CHECK(join_record_take(good, 4, "192.168.1.20", 1883, &row));
    CHECK(!strcmp(row.uri, "mqtt://192.168.1.20:1883") && !strcmp(row.id, "a1b2") && !strcmp(row.name, "Home"));
    join_text_t websocket[] = {{"v", "1"}, {"id", "a1b2"}, {"name", "Home"}, {"tr", "ws"}, {"path", "/api/lumilang/mqtt"}};
    CHECK(join_record_take(websocket, 5, "10.0.0.2", 8123, &row) && !strcmp(row.uri, "ws://10.0.0.2:8123/api/lumilang/mqtt"));
    join_text_t skipped[][4] = {
        {{"v", "2"}, {"id", "a"}, {"name", "n"}, {"tr", "mqtt"}},
        {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "http"}},
        {{"v", "1"}, {"id", "a"}, {"name", "n"}, {"tr", "ws"}},
        {{"v", "1"}, {"id", "a/b"}, {"name", "n"}, {"tr", "mqtt"}},
        {{"v", "1"}, {"id", "a"}, {"name", ""}, {"tr", "mqtt"}},
        {{"v", NULL}, {"id", "a"}, {"name", "n"}, {"tr", "mqtt"}},
    };
    for (size_t index = 0; index < sizeof skipped / sizeof skipped[0]; index++) {
        CHECK(!join_record_take(skipped[index], 4, "192.168.1.20", 1883, &row));
    }
    CHECK(!join_record_take(good, 4, "bad host", 1883, &row));
    CHECK(!join_record_take(good, 4, "192.168.1.20", 0, &row));
    char name[80];
    memset(name, 'a', sizeof name);
    memcpy(name + JOIN_NAME_MAX - 2, "\xc3\xa4", 2);   /* an a-umlaut across the cut */
    name[sizeof name - 1] = '\0';
    join_text_t long_name[] = {{"v", "1"}, {"id", "a"}, {"name", name}, {"tr", "mqtt"}};
    CHECK(join_record_take(long_name, 4, "h", 1883, &row) && strlen(row.name) == JOIN_NAME_MAX - 2);
    join_text_t quoted[] = {{"v", "1"}, {"id", "a"}, {"name", "My \"Home\\\n"}, {"tr", "mqtt"}};
    CHECK(join_record_take(quoted, 4, "h", 1883, &row) && !strcmp(row.name, "My ?Home??"));   /* JSON-safe */

    join_server_t rows[JOIN_SERVERS_MAX];
    size_t count = 0;
    for (int index = 0; index < 12; index++) {
        join_server_t next = row;
        snprintf(next.id, sizeof next.id, "id%d", index % 10);
        count = join_rows_add(rows, count, &next);
    }
    CHECK(count == JOIN_SERVERS_MAX);
    count = join_rows_add(rows, 1, &rows[0]);
    CHECK(count == 1);   /* one row per id and address */
    join_server_t other = rows[0];
    strcpy(other.uri, "mqtt://192.168.1.66:1883");
    CHECK(join_rows_add(rows, 1, &other) == 2);   /* a second address under one id is listed, not hidden */
}

static void check_typed(void)
{
    join_server_t row;
    CHECK(join_typed_take("192.168.1.20", &row) && !strcmp(row.uri, "mqtt://192.168.1.20:1883") && !row.id[0]);
    CHECK(join_typed_take("ha.local:1884", &row) && !strcmp(row.uri, "mqtt://ha.local:1884"));
    CHECK(join_typed_take("ws://ha:8123/api/lumilang/mqtt", &row) && !strcmp(row.uri, "ws://ha:8123/api/lumilang/mqtt"));
    CHECK(join_typed_take("mqtt://h:1", &row));
    static const char *const refused[] = {"", "mqtts://h", "h/path", "h:", "h:99999", "h:12x", "ws://h:80",
                                          "a b", "user@h", "http://h", "ws://h:80/a b", "ws://h:80/a\r\nX: y",
                                          "ws://h:80/\x7f", "ws://h:80/\xc3\xa4"};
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

#define GOOD_TEXT "\x03v=1\x07id=a1b2\x09name=Home\x07tr=mqtt"

static void check_answers(void)
{
    uint8_t packet[512], copy[512];
    join_server_t row;
    size_t length = answer_make(packet, 0x1234, GOOD_TEXT, sizeof GOOD_TEXT - 1);
    memcpy(copy, packet, length);
    CHECK(!lan_answer_take(copy, length, 0x4321, "192.168.1.20", &row));   /* another question's answer */
    memcpy(copy, packet, length);
    CHECK(lan_answer_take(copy, length, 0x1234, "192.168.1.20", &row) && !strcmp(row.uri, "mqtt://192.168.1.20:1883") &&
          !strcmp(row.name, "Home") && !strcmp(row.id, "a1b2"));   /* the port from the SRV, the address from the sender */
    for (size_t cut = 0; cut < length; cut++) {   /* every truncation is read without a fault, and none is a server */
        memcpy(copy, packet, length);
        CHECK(!lan_answer_take(copy, cut, 0x1234, "192.168.1.20", &row));
    }
    copy[2] = 0;   /* a question, not an answer */
    memcpy(copy + 3, packet + 3, length - 3);
    CHECK(!lan_answer_take(copy, length, 0x1234, "192.168.1.20", &row));
    static const char no_version[] = "\x07id=a1b2\x09name=Home\x07tr=mqtt";
    length = answer_make(packet, 0x1234, no_version, sizeof no_version - 1);
    CHECK(!lan_answer_take(packet, length, 0x1234, "192.168.1.20", &row));
    static const char many[] = "\x03g=1\x03h=1\x03i=1\x03j=1\x03k=1\x03m=1\x03n=1\x03o=1\x03v=1\x07id=a1b2\x09name=Home\x07tr=mqtt";
    length = answer_make(packet, 0x1234, many, sizeof many - 1);
    CHECK(lan_answer_take(packet, length, 0x1234, "192.168.1.20", &row));   /* eight other keys first hide nothing */
    static const char overrun[] = "\x03v=1\x07id=a1b2\x09name=Home\x30tr=mqtt";   /* a string longer than the record */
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
    CHECK(count == 1 && !strcmp(rows[0].uri, "mqtt://127.0.0.1:1883"));   /* the address it answered from */
    CHECK(took_ms < JOIN_BROWSE_MS);   /* a complete answer ends the browse before its limit */
}

/* mqtt_link_mac.c against PSA's HMAC: keys shorter than, as long as and longer than a SHA-256 block. */
static void check_mac(void)
{
    static const size_t KEYS[] = {1, 6, 64, 65, 95}, MESSAGES[] = {0, 1, 63, 600};   /* PSA takes no empty key */
    char key[96], message[601];
    for (size_t key_index = 0; key_index < 5; key_index++) {
        for (size_t message_index = 0; message_index < 4; message_index++) {
            for (size_t index = 0; index < KEYS[key_index]; index++) {
                key[index] = (char) ('a' + index % 26);
            }
            key[KEYS[key_index]] = '\0';
            memset(message, 'm', MESSAGES[message_index]);
            message[MESSAGES[message_index]] = '\0';
            const char *parts[] = {message};
            uint8_t mine[32], reference[32];
            CHECK(join_mac(key, parts, 1, mine));
            reference_mac(key, KEYS[key_index], message, MESSAGES[message_index], reference);
            CHECK(!memcmp(mine, reference, 32));
        }
    }
    const char *parts[] = {"proof", "", "c"};
    uint8_t mine[32], reference[32];
    CHECK(join_mac("123456", parts, 3, mine));
    reference_mac("123456", 6, "proof..c", 8, reference);
    CHECK(!memcmp(mine, reference, 32));
}

#define KEY "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

/* The server's `wrong` draws a new code and is answered with nothing; a body's pairing key is 64 lowercase hex or none. */
static void check_messages(void)
{
    char payload[1200];
    join_login_t login;
    join_window_t window = window_of("123456", "0011223344556677");
    CHECK(join_adopt_take(&window, "s1", "wrong", 5, &login, s_reply, scripted_word) == JOIN_RENEWED);
    CHECK(!s_reply[0] && strcmp(window.code, "123456"));
    CHECK(join_adopt_take(&window, "s1", "c.0011", 6, &login, s_reply, scripted_word) == JOIN_RENEWED);   /* a short challenge */
    window = window_of("123456", "0011223344556677");
    size_t length = sign("123456", "0011223344556677",
                         "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"a\",\"key\":\"" KEY "\"}", payload);
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_ADOPTED &&
          !strcmp(login.key, KEY));
    length = sign("123456", "0011223344556677",
                  "{\"v\":1,\"server\":\"s1\",\"uri\":\"mqtt://h:1883\",\"login\":\"a\",\"key\":\"0123ABCD\"}", payload);
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
    window = window_of("123456", "0011223344556677");
    length = sign("123456", "0011223344556677", MESSAGE, payload);
    payload[length - 1] = '\0';   /* a NUL inside the signed text */
    CHECK(join_adopt_take(&window, "s1", payload, length, &login, s_reply, scripted_word) == JOIN_RENEWED);
}

int main(int argument_count, char **arguments)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        printf("FAIL psa_crypto_init\n");
        return 1;
    }
    check_vectors(argument_count > 1 ? arguments[1] : "");
    check_adopt();
    check_mac();
    check_messages();
    check_one_proof();
    check_records();
    check_typed();
    check_answers();
    if (argument_count > 2 && !strcmp(arguments[2], "--browse")) {
        check_browse();
    }
    printf("%d checks, %d failures\n", s_checks, s_failures);
    return s_failures != 0;
}
