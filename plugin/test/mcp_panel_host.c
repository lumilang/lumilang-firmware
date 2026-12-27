/* @req SEC-29. mcp-link's core on a host, driven by a line a word: the vectors' questions, and a panel whose clock, storage,
 * broker and glass are lines. Fields are parted by tabs; bytes are hexadecimal; an answer ends with a line ".". */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "cap_pair.h"
#include "mcp_core.h"
#include "mcp_values.h"
#include "mcp_wrap.h"

#define FIELDS 12
static char *s_field[FIELDS];
static uint8_t s_fixed[32];        /* what the next 32 random bytes are, for a vector */
static bool s_is_fixed;

static uint64_t s_now = 1798300000, s_up_ms = 1000;
static bool s_time = true, s_screen;
static int s_saves = -1;           /* saves that still succeed; -1: all */
static char s_pairing[] = "mqtts://pair.example.org:8884";
static const char *s_show_why, *s_run_why;
static struct {
    char name[16];
    uint8_t bytes[2048];
    size_t length;
} s_store[4];
static mcp_core_t *s_core;

static void hex_print(const void *bytes, size_t length)
{
    for (size_t at = 0; at < length; at++) {
        printf("%02x", ((const uint8_t *) bytes)[at]);
    }
}

static size_t hex_read(const char *text, void *out)
{
    size_t length = strlen(text) / 2;
    for (size_t at = 0; at < length; at++) {
        unsigned value;
        sscanf(text + 2 * at, "%2x", &value);
        ((uint8_t *) out)[at] = (uint8_t) value;
    }
    return length;
}

static bool world_now(uint64_t *seconds) { *seconds = s_now; return s_time; }
static uint64_t world_uptime(void) { return s_up_ms; }
static void world_random(void *bytes, size_t count)
{
    if (s_is_fixed && count == sizeof s_fixed) {
        memcpy(bytes, s_fixed, count);
    } else if (getrandom(bytes, count, 0) != (ssize_t) count) {
        abort();
    }
}
static int slot_of(const char *name)
{
    int empty = -1;
    for (int slot = 0; slot < 4; slot++) {
        if (!strcmp(s_store[slot].name, name)) {
            return slot;
        }
        empty = empty < 0 && !s_store[slot].name[0] ? slot : empty;
    }
    return empty;
}
static size_t world_load(const char *name, void *bytes, size_t room)
{
    int slot = slot_of(name);
    size_t length = s_store[slot].length;
    if (!length || length > room) {
        return 0;
    }
    memcpy(bytes, s_store[slot].bytes, length);
    return length;
}
static bool world_save(const char *name, const void *bytes, size_t length)
{
    if (!s_saves) {
        return false;
    }
    s_saves -= s_saves > 0;
    int slot = slot_of(name);
    strcpy(s_store[slot].name, name);
    memcpy(s_store[slot].bytes, bytes, length);
    s_store[slot].length = length;
    return true;
}
static void world_erase(const char *name)
{
    memset(&s_store[slot_of(name)], 0, sizeof s_store[0]);
    printf("erase\t%s\n", name);
}
static bool world_dial(const mcp_call_t *call)
{
    printf("dial\t%d\t%s\t%s\t", call->kind, call->address, call->client);
    hex_print(call->certificate, call->certificate_length);
    printf("\n");
    return true;
}
static void world_hang_up(void) { printf("hangup\n"); }
static bool world_send(const char *topic, const void *bytes, size_t length, int qos)
{
    printf("send\t%s\t%d\t", topic, qos);
    hex_print(bytes, length);
    printf("\n");
    return true;
}
/* The next answer to a POST: a status and its body; 0: none comes. */
static int s_post_status;
static char s_post_body[8192];
static int world_post(const char *address, const char *body, char *answer, size_t room)
{
    printf("post\t%s\t%s\n", address, body);
    snprintf(answer, room, "%s", s_post_body);
    return s_post_status;
}
static const char *world_show(uint32_t ticket, bool state, const char *json, size_t length)
{
    if (!json) {
        s_screen = false;
        printf("clear\n");
        return NULL;
    }
    if (s_show_why) {
        return s_show_why;
    }
    s_screen = true;
    printf("show\t%" PRIu32 "\t%d\t%.*s\n", ticket, state, (int) length, json);
    return NULL;
}
static bool world_screen_up(void) { return s_screen; }
static const char *world_run(const char *line)
{
    if (!s_run_why) {
        printf("run\t%s\n", line);
    }
    return s_run_why;
}
static void world_stop(unsigned permissions) { printf("stop\t%u\n", permissions & 0xff); }
static const char *world_fact(const char *name)
{
    return !strcmp(name, "pairing") ? s_pairing : !strcmp(name, "board") ? "test-board" : "1.0";
}
static void world_size(int *width, int *height) { *width = 480; *height = 320; }

static const mcp_world_t WORLD = {
    world_now, world_uptime, world_random, world_load, world_save, world_erase, world_dial, world_hang_up, world_send, world_post, world_show, world_screen_up,
    world_run, world_stop, world_fact, world_size, 32768,
};

static bool hex_sink(void *context, const char *bytes, size_t count)
{
    (void) context;
    hex_print(bytes, count);
    return true;
}

/* --- the vectors */

static void question(void)
{
    static uint8_t bytes[65536], out[66000];
    const char *what = s_field[0];
    char text[512];
    uint8_t open[MCP_OPEN], secret[64], key[32];
    const mcp_ends_t ends = {.panel = s_field[1], .pairing = s_field[2], .session = s_field[3]};
    if (!strcmp(what, "code_read")) {
        printf("%s\n", mcp_code_read(s_field[1], text) ? text : "null");
    } else if (!strcmp(what, "panel_id")) {
        bool good = mcp_bytes_of(s_field[1], strlen(s_field[1]), open, sizeof open) && mcp_key_good(open) && mcp_key_id(open, text);
        printf("%s\n", good ? text : "null");
    } else if (!strcmp(what, "exchange")) {
        pair_exchange_t pair = {.code = s_field[1], .panel = s_field[2], .server = s_field[3]};
        uint8_t share[PAIR_SHARE];
        hex_read(s_field[4], pair.panel_nonce);
        hex_read(s_field[5], pair.server_nonce);
        s_is_fixed = true;
        hex_read(s_field[6], s_fixed);
        pair.server_share[0] = 9;   /* any point: only this side's share is read */
        bool good = pair_answer(&pair, world_random, share, secret);
        memcpy(pair.server_share, share, sizeof share);
        hex_read(s_field[7], s_fixed);
        good = good && pair_answer(&pair, world_random, share, secret);
        s_is_fixed = false;
        if (good) {
            hex_print(pair.server_share, PAIR_SHARE);
            printf(" ");
            hex_print(share, sizeof share);
            printf(" ");
            hex_print(secret, sizeof secret);
        }
        printf("%s\n", good ? "" : "null");
    } else if (!strcmp(what, "tag")) {
        hex_read(s_field[1], secret);
        printf("%s\n", mcp_tag(secret, s_field[2], s_field[3], strlen(s_field[3]), text) ? text : "null");
    } else if (!strcmp(what, "pairing_id")) {
        hex_read(s_field[1], secret);
        printf("%s\n", mcp_pairing_id(secret, text) ? text : "null");
    } else if (!strcmp(what, "bind")) {
        int size = snprintf(text, sizeof text, "lumilang-mcp-bind-1\n%s\n%s\n%s", s_field[3], s_field[4], s_field[1]);
        printf("%s\n", mcp_bytes_of(s_field[1], strlen(s_field[1]), open, sizeof open) && mcp_verify(open, text, (size_t) size, s_field[2], strlen(s_field[2]))
                           ? "true" : "false");
    } else if (!strcmp(what, "offer_open")) {
        uint8_t tag[PAIR_TAG];
        const char *dot = strchr(s_field[2], '.');
        hex_read(s_field[1], secret);
        bool good = dot && dot - s_field[2] == 64;
        size_t length = 0;
        if (good) {
            strncpy(text, s_field[2], 64);
            text[64] = '\0';
            hex_read(text, tag);
            length = hex_read(dot + 1, bytes);
        }
        good = good && pair_open(secret, tag, bytes, length, (char *) out, sizeof out);
        printf("%s\n", good ? (char *) out : "null");
    } else if (!strcmp(what, "certificate")) {
        size_t length = hex_read(s_field[1], bytes);
        printf("%s\n", mcp_bytes_of(s_field[2], strlen(s_field[2]), open, sizeof open) && mcp_certificate_good(bytes, length, open, strtoull(s_field[3], NULL, 10))
                           ? "true" : "false");
    } else if (!strcmp(what, "frame_take")) {   /* panel pairing session up public last now frame */
        mcp_frame_t frame;
        size_t length = hex_read(s_field[8], bytes);
        bool good = mcp_bytes_of(s_field[5], strlen(s_field[5]), open, sizeof open) &&
                    mcp_frame_take(open, !strcmp(s_field[4], "up"), &ends, (uint32_t) strtoul(s_field[6], NULL, 10), strtoull(s_field[7], NULL, 10),
                                   (char *) bytes, length, &frame);
        if (good) {
            printf("%" PRIu32 " %s %.*s\n", frame.sequence, frame.kind, (int) frame.length, frame.payload);
        } else {
            printf("null\n");
        }
    } else if (!strcmp(what, "session_id")) {
        size_t length = hex_read(s_field[1], bytes);
        uint8_t hash[32];
        join_sha256(bytes, length, hash);
        length = hex_read(s_field[2], bytes);
        printf("%s\n", mcp_session_id(hash, bytes, length, text) ? text : "null");
    } else if (!strcmp(what, "up_key")) {
        mcp_key_t once = {0};
        hex_read(s_field[1], once.secret);
        bool good = mcp_bytes_of(s_field[2], strlen(s_field[2]), open, sizeof open) && mcp_up_key(&once, open, s_field[3], key);
        hex_print(key, good ? sizeof key : 0);
        printf("%s\n", good ? "" : "null");
    } else if (!strcmp(what, "up_seal")) {
        size_t length = hex_read(s_field[6], bytes);
        hex_read(s_field[4], key);
        size_t made = mcp_seal(key, &ends, (uint32_t) strtoul(s_field[5], NULL, 10), (char *) bytes, length, out, sizeof out);
        hex_print(out, made);
        printf("%s\n", made ? "" : "null");
    } else if (!strcmp(what, "frame_make")) {   /* panel pairing session up private sequence expiry kind payload */
        mcp_key_t own = {0};
        hex_read(s_field[5], own.secret);
        size_t made = mcp_frame_make(&own, !strcmp(s_field[4], "up"), &ends, (uint32_t) strtoul(s_field[6], NULL, 10), strtoull(s_field[7], NULL, 10),
                                     s_field[8], s_field[9], (char *) out, sizeof out);
        hex_print(out, made);
        printf("%s\n", made ? "" : "null");
    } else if (!strcmp(what, "request")) {      /* a new key: its request, its open point and its private form */
        mcp_key_t own;
        uint8_t der[MCP_KEY_DER];
        size_t made = mcp_key_make(&own) ? mcp_request(&own, out) : 0;
        mcp_key_der(&own, der);
        hex_print(out, made);
        printf(" ");
        hex_print(der, sizeof der);
        printf("\n");
    } else if (!strcmp(what, "wrap")) {
        char *exact = malloc(strlen(s_field[1]) / 2 + 1);
        printf("%s\n", mcp_wrap(exact, hex_read(s_field[1], exact), hex_sink, NULL) ? "" : "null");
        free(exact);
    } else {
        printf("unknown\n");
    }
}

/* --- the panel */

static void view_print(void)
{
    cap_mcp_view_t view;
    mcp_core_view(s_core, &view);
    printf("view\t{\"page\":%d,\"code\":\"%s\",\"valid\":%d,\"next\":%d,\"number\":\"%s\",\"asking\":\"%s\",\"live\":%d,\"connected\":%d,\"ended\":%d,\"replaced\":%d,"
           "\"account\":\"%s\",\"until\":%" PRId64 ",\"renew\":%d,\"permissions\":%u,\"refused\":\"%s\",\"busy\":%d,\"unsaved\":%d}\n",
           view.page, view.code, view.valid_s, view.next_s, view.number, view.asking, view.live, view.connected, view.ended, view.replaced, view.account, view.until,
           view.renew, view.permissions, view.refused ? view.refused : "", mcp_core_busy(s_core), view.unsaved);
}

static const char *or_null(const char *text)
{
    static char kept[2][64];
    static int turn;
    turn ^= 1;
    snprintf(kept[turn], sizeof kept[turn], "%s", text);
    return *text ? kept[turn] : NULL;
}

/* What only moves the clocks. */
static bool clock_act(const char *what)
{
    uint64_t count = strtoull(s_field[1], NULL, 10);
    if (!strcmp(what, "now")) {
        s_time = strcmp(s_field[1], "none") != 0;
        s_now = s_time ? count : s_now;
        return true;
    }
    if (!strcmp(what, "pass")) {               /* seconds, both clocks */
        s_up_ms += count * 1000;
        s_now += count;
    } else if (!strcmp(what, "pass-ms")) {
        s_up_ms += count;
    } else if (!strcmp(what, "pass-unknown")) { /* powered, with a clock that stands still */
        s_up_ms += count * 1000;
    } else {
        return false;
    }
    mcp_core_step(s_core);
    return true;
}

static void act(void)
{
    static char bytes[70000];
    const char *what = s_field[0];
    if (!strcmp(what, "start")) {
        mcp_core_close(s_core);
        s_core = mcp_core_open(&WORLD);
        s_screen = false;
    } else if (!strcmp(what, "power-cut")) {   /* nothing is said or saved on the way out */
        free(s_core);
        s_core = mcp_core_open(&WORLD);
        s_screen = false;
    } else if (clock_act(what)) {
        /* done */
    } else if (!strcmp(what, "post-answer")) {
        s_post_status = atoi(s_field[1]);
        s_post_body[hex_read(s_field[2], s_post_body)] = '\0';
    } else if (!strcmp(what, "up")) {
        mcp_link_up(s_core);
    } else if (!strcmp(what, "down")) {
        mcp_link_down(s_core, !strcmp(s_field[1], "refused"));
    } else if (!strcmp(what, "delivered")) {
        mcp_link_delivered(s_core);
    } else if (!strcmp(what, "message")) {
        char *exact = malloc(strlen(s_field[1]) / 2 + 1);   /* its own size, so that a read past the end is seen */
        size_t length = hex_read(s_field[1], exact);
        mcp_link_message(s_core, exact, length, !strcmp(s_field[2], "retained"));
        free(exact);
    } else if (!strcmp(what, "person")) {
        mcp_person(s_core, (cap_mcp_act_t) atoi(s_field[1]), atoi(s_field[2]));
    } else if (!strcmp(what, "input")) {
        mcp_input(s_core, s_field[1], s_field[3][0] ? "value" : "tap", or_null(s_field[3]));
    } else if (!strcmp(what, "shown")) {
        mcp_shown(s_core, (uint32_t) atoi(s_field[1]), or_null(s_field[2]));
    } else if (!strcmp(what, "replied")) {
        bytes[hex_read(s_field[1], bytes)] = '\0';
        mcp_replied(s_core, bytes, false);
    } else if (!strcmp(what, "saves")) {
        s_saves = atoi(s_field[1]);
    } else if (!strcmp(what, "show-why")) {
        s_show_why = or_null(s_field[1]);
    } else if (!strcmp(what, "no-service")) {
        s_pairing[0] = '\0';
    } else if (!strcmp(what, "stored")) {
        for (int slot = 0; slot < 4; slot++) {
            if (s_store[slot].name[0]) {
                printf("stored\t%s\t", s_store[slot].name);
                hex_print(s_store[slot].bytes, s_store[slot].length);
                printf("\n");
            }
        }
    } else {
        printf("unknown\t%s\n", what);
    }
    if (s_core) {
        view_print();
    }
}

int main(void)
{
    static char line[300000];
    static char none[] = "";
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = '\0';
        char *rest = line;
        for (int index = 0; index < FIELDS; index++) {
            s_field[index] = rest ? strsep(&rest, "\t") : none;
        }
        if (s_field[0][0] == '?') {
            s_field[0]++;
            question();
        } else {
            act();
        }
        printf(".\n");
        fflush(stdout);
    }
    mcp_core_close(s_core);
    return 0;
}
