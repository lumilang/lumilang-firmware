/* @req PLG-94
 * @req PLG-93
 *
 * lumilang-remote against the real mqtt-link and a scripted broker.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_mqtt.h"
#include "plug.h"
#include "fakes.h"
#include "hostplug.h"

#define TOPIC(leaf) "disp/host-test/dn/lumilang/" leaf
#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":{\"$\":\"n\"}}}"
#define NEXT "{\"lumilang\":1,\"id\":\"next\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"

static void pass(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

static const char *last(void)
{
    return fake_mqtt_last_publish_payload();
}

/* `payload` delivered with only `room` bytes of internal RAM above the reserve. */
static void tight(const char *topic, const char *payload, size_t room)
{
    fake_heap_internal_free = PLUG_HEAP_RESERVE + room;
    fake_mqtt_deliver(topic, payload);
    fake_heap_internal_free = SIZE_MAX;
}

/* `text` to `topic` in `piece`-byte pieces, as esp-mqtt cuts it. */
static void in_pieces(const char *topic, const char *text, size_t piece)
{
    size_t n = strlen(text);
    char buf[1025];
    for (size_t off = 0; off < n; off += piece) {
        size_t k = n - off < piece ? n - off : piece;
        memcpy(buf, text + off, k);
        buf[k] = '\0';
        fake_mqtt_deliver_fragment(off ? NULL : topic, buf, (int) n, (int) off);
    }
}

/* No cap on a state or a patch and no copy of either's text: 6 KB of state
 * in 640-byte pieces is taken, and a patch is merged into it as trees; one
 * with no room above PLUG_HEAP_RESERVE is refused and the state stays.
 * @req CAP-6 */
static void state_without_cap(void)
{
    static char st[7000];
    size_t n = (size_t) snprintf(st, sizeof st, "{\"n\":\"big\",\"pad\":\"");
    memset(st + n, 'p', 6000);
    n += 6000;
    snprintf(st + n, sizeof st - n, "\"}");
    in_pieces(TOPIC("state"), st, 640);
    pass();
    hp_eq_str(hp_state_str("n"), "big", "a 6 KB state in 640-byte pieces is taken");
    int reports = fake_mqtt_publish_count();
    tight(TOPIC("patch"), "{\"n\":\"small\"}", 10);
    hp_check(fake_mqtt_publish_count() == reports + 1 && strstr(last(), "\"what\":\"patch\",\"why\":\"no_memory\"") != NULL,
             "a patch with no room above the reserve is refused");
    /* Room to read the patch, none to merge it into 6 KB of state. */
    reports = fake_mqtt_publish_count();
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 3000;
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"small\"}");
    pass();
    fake_heap_internal_free = SIZE_MAX;
    hp_check(fake_mqtt_publish_count() > reports && strstr(last(), "\"what\":\"patch\",\"why\":\"no_memory\"") != NULL,
             "a patch whose merge would dip below the reserve is refused");
    hp_eq_str(hp_state_str("n"), "big", "the state a patch was refused against stays");
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"small\"}");   /* tier 1 records 4 KB of state */
    fake_mqtt_deliver(TOPIC("patch"), "{\"k\":2}");
    pass();
    hp_eq_str(hp_state_str("k"), "2", "and it takes the next patch");
    fake_mqtt_deliver(TOPIC("patch"), "{\"a\":1}");
    fake_mqtt_deliver(TOPIC("patch"), "{\"a\":null,\"b\":2}");
    pass();
    hp_check(hp_state_str("a") == NULL, "two patches before a tick fold into one, a null still removing");
    hp_eq_str(hp_state_str("b"), "2", "and the second patch's key is there");
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"one\",\"k\":1}");
    pass();
}

static void pieces(void)
{
    /* Pieces as esp-mqtt cuts them, nothing reassembled: seven bytes at a time
     * builds it; a piece that breaks the grammar is refused on that piece;
     * a gap drops the message. @req CAP-6 */
    size_t plen = strlen(NEXT);
    for (size_t off = 0; off < plen; off += 7) {
        char piece[8] = { 0 };
        memcpy(piece, NEXT + off, plen - off < 7 ? plen - off : 7);
        fake_mqtt_deliver_fragment(off ? NULL : TOPIC("doc"), piece, (int) plen, (int) off);
    }
    pass();
    hp_eq_str(hp_doc(), NEXT, "a document in seven-byte pieces renders whole");
    int before = fake_mqtt_publish_count();
    fake_mqtt_deliver_fragment(TOPIC("doc"), "{\"lumilang\":1,,", 400, 0);
    hp_check(fake_mqtt_publish_count() == before + 1 &&
             strstr(last(), "\"why\":\"parse\",\"bytes\":400,\"line\":1,\"col\":12}") != NULL,
             "a document that breaks on its first piece is refused on it, saying where");
    fake_mqtt_deliver_fragment(NULL, "\"id\":\"x\"}", 400, 12);
    hp_eq_int(fake_mqtt_publish_count(), before + 1, "and its later pieces say nothing further");
    fake_mqtt_deliver_fragment(TOPIC("doc"), "{\"lumilang\":1,", 400, 0);
    fake_mqtt_deliver_fragment(NULL, "\"id\":\"x\"", 400, 50);
    hp_check(strstr(last(), "\"why\":\"dropped\"") != NULL, "a gap between pieces drops the message");
    hp_eq_str(hp_doc(), NEXT, "and the document up stays up");
}

/* A refused message gives back every byte it took, whatever piece it broke
 * on - its reader, its half-built tree - and the document up stays up.
 * Measured with ASan's own count, so HOST_SANITIZE=0 measures nothing.
 * @req CAP-6 */
#ifdef __SANITIZE_ADDRESS__
size_t __sanitizer_get_current_allocated_bytes(void);   /* ASan's own count */
static size_t heap_now(void) { return __sanitizer_get_current_allocated_bytes(); }
#else
static size_t heap_now(void) { return 0; }
#endif

static void cut_and_send_to(const char *topic, const char *doc, size_t n, size_t cut)
{
    char head[256] = { 0 };
    memcpy(head, doc, cut);
    fake_mqtt_deliver_fragment(topic, head, (int) n, 0);
    if (cut < n) fake_mqtt_deliver_fragment(NULL, doc + cut, (int) n, (int) cut);
}

/* `bad` sent cut at every byte: how many cuts kept any of what they took. */
static size_t cuts_that_leak(const char *topic, const char *bad, size_t n)
{
    size_t leaked = 0;
    cut_and_send_to(topic, bad, n, n);            /* warms the fake broker's kept report */
    for (size_t cut = 1; cut <= n; cut++) {
        size_t before = heap_now();
        cut_and_send_to(topic, bad, n, cut);
        if (heap_now() != before) leaked++;
    }
    return leaked;
}

/* The same for a state and a patch, and for one refused by the reserve. */
static void state_refusals_free_everything(void)
{
    static const char bad[] = "{\"n\":\"x\",\"a\":[1,2,],\"b\":1}";
    hp_eq_int((int) cuts_that_leak(TOPIC("state"), bad, sizeof bad - 1), 0,
              "a state refused on any piece gives back every byte");
    hp_eq_int((int) cuts_that_leak(TOPIC("patch"), bad, sizeof bad - 1), 0,
              "a patch refused on any piece gives back every byte");
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 900;
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"0123456789012345678901234567890123456789\"}");
    size_t before = heap_now();
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"0123456789012345678901234567890123456789\"}");
    fake_heap_internal_free = SIZE_MAX;
    hp_check(heap_now() == before && strstr(last(), "\"why\":\"no_memory\"") != NULL,
             "a patch the reserve refuses gives back every byte");
    pass();
    hp_eq_str(hp_state_str("n"), "two", "and the state up is the one before");
}

static void refusals_free_everything(void)
{
    static const char bad[] = "{\"lumilang\":1,\"id\":\"b\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"},,}";
    size_t n = sizeof bad - 1;
    hp_eq_int((int) cuts_that_leak(TOPIC("doc"), bad, n), 0, "a refusal on any piece gives back every byte");
    fake_mqtt_deliver_fragment(TOPIC("doc"), bad, (int) n + 40, 0);
    fake_mqtt_deliver_fragment(NULL, bad, (int) n + 40, (int) n + 10);   /* warm the "dropped" report */
    size_t before = heap_now();
    fake_mqtt_deliver_fragment(TOPIC("doc"), bad, (int) n + 40, 0);
    fake_mqtt_deliver_fragment(NULL, bad, (int) n + 40, (int) n + 10);
    hp_eq_int((int) (heap_now() - before), 0, "a gap gives back the half-built tree");
    fake_mqtt_deliver_fragment(TOPIC("doc"), bad, (int) n + 40, 0);
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    before = heap_now();
    fake_mqtt_deliver_fragment(TOPIC("doc"), bad, (int) n + 40, 0);
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    hp_eq_int((int) (heap_now() - before), 0, "and so does a session lost mid-document");
    pass();
    hp_eq_str(hp_doc(), NEXT, "and the document up is the one before");
}

/* The text is never held, so its length is no limit: 70 KB of it, mostly
 * white space, streamed in 1 KB pieces, renders. @req CAP-6 */
static void big_document(void)
{
    static char big[72000];
    size_t n = (size_t) snprintf(big, sizeof big, "{\"lumilang\":1,\"id\":\"big\",");
    memset(big + n, ' ', 70000);
    n += 70000;
    n += (size_t) snprintf(big + n, sizeof big - n, "\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}");
    for (size_t off = 0; off < n; off += 1024) {
        char piece[1025] = { 0 };
        memcpy(piece, big + off, n - off < 1024 ? n - off : 1024);
        fake_mqtt_deliver_fragment(off ? NULL : TOPIC("doc"), piece, (int) n, (int) off);
    }
    pass();
    hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"big\"") != NULL,
             "a document of more than 64 KiB of text renders");
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    pass();                                   /* mqtt-link starts its client */
    fake_mqtt_connect();
    hp_check(fake_mqtt_subscribe_count() >= 4, "doc, state and patch are subscribed with ctrl");
    /* What a server discovers this panel by. @req DEV-18 */
    const char *announce = fake_mqtt_published("disp/host-test/up/announce", NULL, NULL);
    hp_check(announce && strstr(announce, "\"remote\":true"),
             "mqtt-link's announce says a remote screen is composed in (was: %s)",
             announce ? announce : "(none)");
    hp_check(announce && !strstr(announce, "\"board\"") && !strstr(announce, "\"display\""),
             "a core that names no board or glass leaves both out (was: %s)",
             announce ? announce : "(none)");

    hp_open("lumilang-remote");
    pass();
    hp_check(strstr(hp_doc(), "remote.wait") != NULL, "before a document: the placeholder");
    hp_eq_str(hp_state_str("sys_id"), "host-test", "naming this panel");
    hp_eq_str(hp_state_str("sys_link"), "up", "and its link");

    const char *head = "{\"lumilang\":1,\"id\":\"page\",";
    int cut = (int) strlen(head);
    fake_mqtt_deliver_fragment(TOPIC("doc"), head, (int) strlen(PAGE), 0);
    fake_mqtt_deliver_fragment(NULL, PAGE + cut, (int) strlen(PAGE), cut);
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"one\",\"k\":1}");
    pass();
    hp_eq_str(hp_doc(), PAGE, "a document in two pieces renders whole");
    hp_eq_str(hp_state_str("n"), "one", "with the retained state");
    hp_eq_str(fake_mqtt_last_publish_topic(), "disp/host-test/up/lumilang/report", "and a report");
    hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"page\"") != NULL, "saying it was built");

    state_without_cap();
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"two\",\"k\":null}");
    pass();
    hp_eq_str(hp_state_str("n"), "two", "a patch changes a key");
    hp_check(hp_state_str("k") == NULL, "and null removes one");

    hp_emit("tap.l");
    hp_eq_str(fake_mqtt_last_publish_topic(), "disp/host-test/up/lumilang/emit", "an emit goes up");
    hp_eq_str(last(), "{\"doc\":\"page\",\"v\":\"tap.l\"}", "naming the document and the verb");

    hp_refuse_next_render();
    fake_mqtt_deliver(TOPIC("doc"), NEXT);
    pass();
    hp_check(strstr(last(), "\"what\":\"doc\",\"why\":\"render\"") != NULL, "a refused render is reported");
    hp_eq_str(hp_doc(), PAGE, "and the last good document stays");

    pieces();
    refusals_free_everything();
    state_refusals_free_everything();

    fake_mqtt_deliver(TOPIC("patch"), "not json");
    hp_check(strstr(last(), "\"what\":\"patch\",\"why\":\"parse\"") != NULL, "so is a patch that is not an object");

    /* No copy is kept once rendered: reopened over its own screen it patches;
     * once another screen took the glass, the retained one is asked for. */
    int subs = fake_mqtt_subscribe_count();
    hp_open("lumilang-remote");
    hp_check(fake_mqtt_subscribe_count() == subs && !strcmp(hp_doc(), NEXT),
             "reopened over its own screen, the document stays up");
    hp_glass_lost();
    hp_open("lumilang-remote");
    hp_check(fake_mqtt_subscribe_count() > subs, "reopened after it left the glass, it is asked for again");
    hp_check(strstr(hp_doc(), "remote.wait") != NULL, "with the placeholder up meanwhile");
    fake_mqtt_deliver(TOPIC("doc"), PAGE);
    pass();
    hp_eq_str(hp_doc(), PAGE, "and the broker's retained copy goes back up");

    fake_mqtt_disconnect();
    pass();
    hp_eq_str(hp_state_str("sys_link"), "down", "offline the document stays, told its link is down");
    hp_emit("tap.l");
    fake_mqtt_connect();
    hp_emit("tap.l");
    hp_check(strstr(last(), "\"dropped\":1") != NULL, "a tap lost offline is counted on the next emit");

    big_document();
    int reports = fake_mqtt_publish_count();
    fake_mqtt_deliver(TOPIC("state"), "");
    hp_eq_int(fake_mqtt_publish_count(), reports, "a cleared state retain is an empty state, not a refusal");
    fake_mqtt_deliver(TOPIC("doc"), "");
    pass();
    hp_check(strstr(hp_doc(), "remote.wait") != NULL, "a cleared retain brings the placeholder back");
    return hp_done("lumilang-remote (plugin)");
}
