/* @req SEC-45. ai-panel's session.c against lumilang-interfaces/vectors/mcp-panel.json, which test_ai_panel.py puts one question a line on
 * stdin as words: bytes in hex, `-` for none. Answers one line each. `self` runs what the vectors cannot ask. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "psa/crypto.h"
#include "mqtt_link_pair.h"
#include "session.h"

static uint8_t s_once[SESSION_KEY];
static int s_failures;

#define CHECK(condition)                                                                     \
    do {                                                                                     \
        if (!(condition)) {                                                                  \
            s_failures++;                                                                    \
            fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);              \
        }                                                                                    \
    } while (0)

/* mqtt_link_join.c's, which pair_open() needs and nothing here calls. */
bool join_same(const uint8_t one[32], const uint8_t other[32]) { return !memcmp(one, other, 32); }

static bool given_random(void *bytes, size_t count)
{
    memcpy(bytes, s_once, count);
    return true;
}

static bool no_random(void *bytes, size_t count)
{
    (void) bytes, (void) count;
    return false;
}

static size_t unhex(const char *text, uint8_t *out)
{
    size_t length = 0;
    unsigned one;
    if (*text == '-') return 0;
    for (; sscanf(text + 2 * length, "%2x", &one) == 1; length++) out[length] = (uint8_t) one;
    return length;
}

static void hex(const void *bytes, size_t length)
{
    for (size_t index = 0; index < length; index++) printf("%02x", ((const uint8_t *) bytes)[index]);
}

static char *word(void)
{
    static char line[200000];
    return scanf("%199999s", line) == 1 ? line : NULL;
}

static void ends_read(session_ends_t *ends, char prologue[400])
{
    prologue[unhex(word(), (uint8_t *) prologue)] = '\0';
    ends->prologue = prologue;
    unhex(word(), ends->link);
    unhex(word(), ends->mcp_public);
    unhex(word(), s_once);
}

/* hello <prologue> <link> <mcp_public> <once> <payload>: the first Noise message. welcome, the same and the second: its payload and both
 * keys. judge, the same with the two first bytes too: what became of it. */
static void ask_exchange(char what)
{
    session_ends_t ends;
    session_t session;
    char prologue[400], payload[SESSION_HANDSHAKE];
    uint8_t out[SESSION_HELLO], message[400] = {3, 2};
    ends_read(&ends, prologue);
    payload[unhex(word(), (uint8_t *) payload)] = '\0';
    session = (session_t) {.max = 100};
    size_t length = session_hello(&session, &ends, given_random, payload, out);
    if (what == 'h') {
        hex(out + 2, length - 2);
    } else {
        length = what == 'j' ? unhex(word(), message) : 2 + unhex(word(), message + 2);
        uint8_t up[SESSION_KEY], down[SESSION_KEY];
        if (what == 'j') {
            session_welcome_t said = session_welcome(&session, &ends, message, length, payload);
            CHECK(session.live == (said == SESSION_LIVE));
            printf("%s", said == SESSION_LIVE ? "session" : said == SESSION_REFUSED ? "no" : "null");
        } else if (session_welcome_open(&session, &ends, message, length, payload, up, down) < 0) {
            printf("null");
        } else {
            hex(payload, strlen(payload));
            printf(" ");
            hex(up, SESSION_KEY);
            printf(" ");
            hex(down, SESSION_KEY);
        }
    }
    printf("\n");
    session_end(&session);
}

/* parts <key> <max> <count> then <now> <part> each: `<number> <kind> <payload>` for each message taken. */
static void ask_parts(void)
{
    session_t session;
    session_message_t message;
    uint8_t key[SESSION_KEY], *part = malloc(100000);
    unhex(word(), key);
    session = (session_t) {.max = (size_t) atol(word())};
    memcpy(session.down, key, sizeof key);
    session.live = true;
    for (int left = atoi(word()); left; left--) {
        uint32_t now = (uint32_t) atol(word());
        size_t length = unhex(word(), part);
        if (session_take(&session, part, length, now, &message)) {
            printf("%lu %s ", (unsigned long) message.number, message.kind);
            hex(message.payload, message.length);
            printf(" ");
        }
    }
    printf("\n");
    free(part);
    session_end(&session);
}

typedef struct {
    session_t *other;
    int parts, taken;
    size_t length;
    uint32_t number;
    bool broken;
} link_t;

enum { NOW = 1798300000 };

static bool deliver(void *context, const uint8_t *part, size_t length)
{
    link_t *link = context;
    session_message_t message;
    link->parts++;
    CHECK(length <= 2048);   /* values.json: message_up_max */
    if (session_take(link->other, part, length, NOW, &message)) {
        link->taken++;
        link->length = message.length;
        link->number = message.number;
        CHECK(!strcmp(message.kind, "input") && strspn(message.payload, "a") == message.length);
    }
    return !link->broken;
}

/* The connection goes while a message leaves in parts, or a new session begins: nothing more leaves. */
static bool ends_it(void *context, const uint8_t *part, size_t length)
{
    link_t *link = context;
    (void) part, (void) length;
    link->parts++;
    if (link->broken) link->other->next_up = 0;
    else session_end(link->other);
    return true;
}

static bool sends_again(void *context, const uint8_t *part, size_t length)
{
    link_t *link = context;
    (void) part, (void) length;
    CHECK(!session_send(link->other, NOW + 60, "input", "b", sends_again, link));
    link->parts++;
    return true;
}

static void check_send_ends(const char *payload)
{
    session_t panel;
    for (int again = 0; again < 2; again++) {
        panel = (session_t) {.max = 100};
        panel.live = true;
        panel.next_up = 9;
        link_t link = {.other = &panel, .broken = again};
        CHECK(!session_send(&panel, NOW + 60, "input", payload, ends_it, &link) && link.parts == 1 && !panel.sending);
        link = (link_t) {.other = &panel};
        if (again) CHECK(session_send(&panel, NOW + 60, "input", "a", sends_again, &link) && link.parts == 1);
        session_end(&panel);
    }
}

static void check_send(void)
{
    session_t panel, service;
    static char payload[9000];
    panel = (session_t) {.max = 100};
    service = (session_t) {.max = 8192};
    link_t link = {.other = &service};
    CHECK(!session_send(&panel, NOW + 60, "input", "a", deliver, &link) && !link.parts);   /* no session */
    panel.live = service.live = true;
    memset(panel.up, 7, SESSION_KEY);
    memset(service.down, 7, SESSION_KEY);
    for (size_t length = 0; length < 8100; length += length > 990 && length < 1020 ? 1 : 331) {
        memset(payload, 'a', length);
        payload[length] = '\0';
        uint64_t first = panel.next_up;
        link = (link_t) {.other = &service};
        CHECK(session_send(&panel, NOW + 60, "input", payload, deliver, &link));
        CHECK(link.taken == 1 && link.length == length && link.number == first && panel.next_up == first + (uint64_t) link.parts);
        CHECK((size_t) link.parts == (length + 17 + 1023) / 1024);
    }
    check_send_ends(payload);
    memset(payload, 'a', SESSION_MESSAGE_UP);
    payload[SESSION_MESSAGE_UP - 16] = '\0';
    link = (link_t) {.other = &service};
    CHECK(!session_send(&panel, NOW + 60, "input", payload, deliver, &link) && !link.parts);   /* a byte too many */
    payload[SESSION_MESSAGE_UP - 17] = '\0';
    CHECK(session_send(&panel, NOW + 60, "input", payload, deliver, &link) && link.taken == 1);
    uint64_t before = panel.next_up;
    link = (link_t) {.other = &service, .broken = true};
    CHECK(!session_send(&panel, NOW + 60, "input", "aa", deliver, &link) && panel.next_up == before + 1);   /* a number is never used twice */
    panel.next_up = UINT32_MAX;
    link = (link_t) {.other = &service};
    CHECK(session_send(&panel, NOW + 60, "input", "a", deliver, &link) && link.taken == 1);
    CHECK(!session_send(&panel, NOW + 60, "input", "a", deliver, &link) && link.taken == 1);
    panel.next_up = UINT32_MAX;
    panel.spent_up = false;
    link = (link_t) {.other = &service};
    CHECK(!session_send(&panel, NOW + 60, "input", payload, deliver, &link) && link.parts == 1 && panel.spent_up);   /* no number for its second part */
    session_end(&panel);
    session_end(&service);
    const session_t NONE = {.max = 100};
    CHECK(!memcmp(&panel, &NONE, sizeof panel));
}

/* A first part whose end never comes is kept only while its message may still be good: values.json's frame_expiry_max_s and clock_tolerance_s. */
static void check_first_part(void)
{
    char payload[2001];
    memset(payload, 'a', 2000);
    payload[2000] = '\0';
    for (uint32_t past = 0; past < 2; past++) {
        session_t panel = {.max = 100, .live = true}, service = {.max = 8192, .live = true};
        link_t link = {.other = &service, .broken = true};
        CHECK(!session_send(&panel, NOW + 300 + 30 + past, "input", payload, deliver, &link) && link.parts == 1 && !link.taken);
        CHECK((service.text == NULL) == past && service.gathering == !past);
        session_end(&panel);
        session_end(&service);
    }
}

/* A `no`, a false welcome and a new hello leave the live session; one hello takes one welcome. */
static void check_old_session(void)
{
    session_ends_t ends;
    session_t session;
    char prologue[400], payload[SESSION_HANDSHAKE];
    uint8_t out[SESSION_HELLO], good[400] = {3, 2}, refusal[400] = {3, 2}, down[SESSION_KEY];
    ends_read(&ends, prologue);
    char hello[200];
    hello[unhex(word(), (uint8_t *) hello)] = '\0';
    size_t length = 2 + unhex(word(), good + 2), refusal_length = 2 + unhex(word(), refusal + 2);
    session = (session_t) {.max = 100};
    CHECK(session_welcome(&session, &ends, good, length, payload) == SESSION_DROPPED);   /* nothing was asked */
    CHECK(!session_hello(&session, &ends, no_random, hello, out) && !session.opening.ready);
    CHECK(session_hello(&session, &ends, given_random, hello, out) && session_welcome(&session, &ends, good, length, payload) == SESSION_LIVE);
    CHECK(session_welcome(&session, &ends, good, length, payload) == SESSION_DROPPED && session.live);
    memcpy(down, session.down, sizeof down);
    session.next_down = 5;
    CHECK(session_hello(&session, &ends, given_random, hello, out) && session.live);
    good[40] ^= 1;
    CHECK(session_welcome(&session, &ends, good, length, payload) == SESSION_DROPPED && session.opening.ready && session.live);
    CHECK(session_welcome(&session, &ends, refusal, refusal_length, payload) == SESSION_REFUSED && !strcmp(payload, "{\"no\":\"clock\"}"));
    CHECK(session.live && session.next_down == 5 && !memcmp(down, session.down, sizeof down) && !session.opening.ready);
    static const uint8_t ZERO[SESSION_KEY];
    CHECK(!memcmp(session.opening.once, ZERO, sizeof ZERO) && !memcmp(session.opening.state.chain, ZERO, sizeof ZERO));
    session_end(&session);
}

int main(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) return 1;
    for (char *what; (what = word());) {
        if (!strcmp(what, "hello") || !strcmp(what, "welcome") || !strcmp(what, "judge")) ask_exchange(*what);
        else if (!strcmp(what, "parts")) ask_parts();
        else check_old_session();
    }
    check_send();
    check_first_part();
    return s_failures != 0;
}
