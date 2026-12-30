/* @req PLG-94
 * @req PLG-93
 * @req PLG-95
 * @req UI-61
 * @req PLG-106
 * @req HA-95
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

#include "test_lumilang_remote_common.h"
#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{n}\"}}"
#define NEXT "{\"lumilang\":1,\"id\":\"next\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"

static int published(void)
{
    handed_off();
    return fake_mqtt_publish_count();
}

static int subscribed(void)
{
    handed_off();
    return fake_mqtt_subscribe_count();
}

static int unsubscribed(void)
{
    handed_off();
    return fake_mqtt_unsubscribe_count();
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
    int reports = published();
    tight(TOPIC("patch"), "{\"n\":\"small\"}", 10);
    hp_check(published() == reports + 1 && strstr(last(), "\"what\":\"patch\",\"why\":\"no_memory\"") != NULL,
             "a patch with no room above the reserve is refused");
    /* Room to read the patch, none to merge it into 6 KB of state. */
    reports = published();
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 3000;
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"small\"}");
    pass();
    fake_heap_internal_free = SIZE_MAX;
    hp_check(published() > reports && strstr(last(), "\"what\":\"patch\",\"why\":\"no_memory\"") != NULL,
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
    int before = published();
    fake_mqtt_deliver_fragment(TOPIC("doc"), "{\"lumilang\":1,,", 400, 0);
    hp_check(published() == before + 1 &&
             strstr(last(), "\"why\":\"parse\",\"bytes\":400,\"line\":1,\"col\":15}") != NULL,
             "a document that breaks on its first piece is refused on it, saying where");
    fake_mqtt_deliver_fragment(NULL, "\"id\":\"x\"}", 400, 15);
    hp_eq_int(published(), before + 1, "and its later pieces say nothing further");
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

/* The renderer's side of plug_image_*, recorded: one slot, and what reached it. */
static uint32_t s_slot;
static const char *s_src;
static size_t s_room = SIZE_MAX;
static int s_puts;
static size_t s_put_len;
static bool s_put_refuses;
static uint8_t *s_lent;          /* the frame on the glass, lent when set */
static size_t s_lent_len;
static int s_lent_back;          /* times it came back through put or abandon */
static int s_loans, s_most_loans;   /* fetches holding it now, and the most at once */
static bool s_worker_ends_next;  /* the worker, on its own core, ends its job inside the next want() */

static size_t s_slots_n = 1;     /* linked images on the glass: s_slot, s_slot + 1, ... */
static uint16_t s_box_width = 480, s_box_height = 320;   /* their drawn box */

static bool t_want(size_t i, plug_image_want_t *out)
{
    if (s_worker_ends_next) {
        s_worker_ends_next = false;
        hp_pump();
    }
    if (i >= s_slots_n || !s_slot) return false;
    *out = (plug_image_want_t) { .slot = s_slot + (uint32_t) i, .src = s_src, .w = s_box_width, .h = s_box_height };
    return true;
}
static void *t_begin(size_t n) { return n <= s_room ? malloc(n) : NULL; }
static void *t_lend(uint32_t slot, size_t *n)
{
    *n = s_lent_len;
    uint8_t *frame = slot == s_slot ? s_lent : NULL;
    if (frame && ++s_loans > s_most_loans) s_most_loans = s_loans;
    return frame;
}
static void t_abandon(void *img)
{
    if (img && img == s_lent) { s_lent_back++; s_loans--; }
    else free(img);
}
static bool t_put(uint32_t slot, void *img, size_t n)
{
    t_abandon(img);
    s_puts++;
    s_put_len = n;
    return slot >= s_slot && slot < s_slot + s_slots_n && !s_put_refuses;
}
static const plug_image_ops_t t_ops = {
    .want = t_want, .begin = t_begin, .lend = t_lend, .put = t_put, .abandon = t_abandon,
};

/* One fetch, start to handoff: submitted in a tick, run, taken in the next. */
static void fetch_round(int wait_ms)
{
    hp_advance_ms(wait_ms);
    hp_tick();
    hp_settle(1000);
    hp_tick();
}

/* A document's link never makes the panel fetch from itself, its link-local neighbours or the cloud metadata address
 * (A-crafted finding F5), written as an address or a name resolving to one: refused, counted, reported once a link. A
 * private LAN address, Home Assistant's, is still fetched, from the address checked (DNS rebinding). @req SEC-23 */
static void link_addresses(void)
{
    static const char *const barred[] = {
        "http://169.254.169.254/latest/meta-data/",
        "http://127.0.0.1:8080/",
        "http://user@127.0.0.1/",
        "http://metadata.evil.example/x",   /* resolves to 169.254.169.254 */
        "http://loop.evil.example/x",       /* resolves to 127.0.0.1 */
        "http://[::1]/",
        "http://[fe80::1]/",
        "http://[::ffff:169.254.169.254]/",
        "http://[::]/",
        "http://0.0.0.0/",
        "http://224.0.0.1/",
    };
    fake_tcp_resolves("169.254.169.254", "169.254.169.254");
    fake_tcp_resolves("127.0.0.1", "127.0.0.1");
    fake_tcp_resolves("0.0.0.0", "0.0.0.0");
    fake_tcp_resolves("224.0.0.1", "224.0.0.1");
    fake_tcp_resolves("metadata.evil.example", "169.254.169.254");
    fake_tcp_resolves("loop.evil.example", "127.0.0.1");
    fake_tcp_resolves("ha.lan", "192.168.1.20");
    s_slot = 9;
    for (size_t i = 0; i < sizeof barred / sizeof barred[0]; i++) {
        int publishes = published(), calls = fake_https_call_count();
        s_src = barred[i];
        fetch_round(70000);
        hp_check(fake_https_call_count() == calls, "%s is not fetched", barred[i]);
        hp_check(published() == publishes + 1 && strstr(last(), "\"what\":\"image\",\"why\":\"address\""),
                 "and is reported refused for its address (was: %s)", last());
        publishes = published();
        fetch_round(70000);
        hp_check(published() == publishes, "once: the next refusal of the same link is only counted");
    }
    int calls = fake_https_call_count();
    s_src = "http://ha.lan:8123/api/lumilang/camera/tok9";
    fetch_round(70000);
    hp_eq_int(fake_https_call_count(), calls + 1, "a link on the LAN is still fetched");

    fake_tcp_rebinds("rebind.evil.example", "192.168.1.30", "127.0.0.1");
    s_src = "http://rebind.evil.example/cam";
    fetch_round(70000);
    hp_eq_int(fake_https_call_count(), calls + 2, "a name that answers a LAN address is fetched");
    hp_eq_str(fake_https_last_address(), "192.168.1.30", "from the address checked, not a second DNS answer (loopback)");
    s_src = "http://nowhere.example/cam";
    fetch_round(70000);
    hp_eq_int(fake_https_call_count(), calls + 2, "a name that does not resolve is not fetched");
    s_slot = 0;
    fetch_round(20000);
}

/* The frame on the glass, lent to the one fetch: a link that breaks off part way leaves neither picture, so it is
 * dropped and asked for whole; a fetch that ends in the middle of a tick is read before the next starts; and a result
 * not read when the app leaves gives its frame back. @req PLG-95 */
static void lent_frames_come_back(void)
{
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"cut\"");
    fake_https_truncate_after(100);
    int puts = s_puts;
    fetch_round(60000);
    hp_eq_int(s_puts, puts + 1, "a frame written over in part is given back to the renderer to drop");
    hp_eq_int((long) s_put_len, 0, "as no frame");
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"whole\"");
    fetch_round(60000);
    hp_check(!fake_https_last_header() || !*fake_https_last_header(), "and asked for again whole, with no If-None-Match");
    fake_https_etag("\"other\"");
    s_put_refuses = true;
    fetch_round(60000);
    s_put_refuses = false;
    fetch_round(60000);
    hp_check(!fake_https_last_header() || !*fake_https_last_header(), "as is one the renderer drops once written in place");

    hp_advance_ms(60000);
    hp_tick();                      /* submitted; the worker has not run it */
    for (int tick = 0; tick < 200; tick++) hp_tick();   /* many passes with the fetch still out */
    s_most_loans = s_loans;
    s_worker_ends_next = true;
    hp_tick();
    hp_eq_int(s_most_loans, 1, "a fetch ending mid-tick is read before its frame is lent again");
    hp_settle(1000);
    hp_tick();
    hp_eq_int(s_loans, 0, "and every loan comes back");

    hp_advance_ms(60000);
    hp_tick();
    hp_pump();                      /* the fetch ends; no tick reads it */
    plug_active()->api->stop();
    hp_eq_int(s_loans, 0, "a result not read when the app leaves gives its frame back");
    hp_tick();
}

/* The URL a box asks for, ended by the format this build decodes. */
static bool asked_for(const char *query)
{
    char want[64];
    snprintf(want, sizeof want, "%sfmt=raw", query);
    const char *url = fake_https_last_url(), *at = strstr(url, want);
    return at && !at[strlen(want)];
}

/* A link is asked for at its drawn box's size, in bounds, in the format the build decodes; a new box is fetched soon
 * and never with another size's ETag; a 400 keeps the frame on the glass, is reported once a link and asked again after a minute; a smaller frame
 * is put. @req PLG-95 */
static void camera_sizes(void)
{
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 48 * 32 * 2);
    fake_https_etag("\"small\"");
    s_slot = 11;
    s_src = "https://ha.local:8123/api/lumilang/camera/tok5";
    int puts = s_puts;
    fetch_round(0);
    hp_check(asked_for("/tok5?w=480&h=320&"), "a link is asked for at its 480x320 box (was %s)", fake_https_last_url());
    hp_eq_int(s_puts, puts + 1, "a frame smaller than the box is put");
    hp_eq_int((long) s_put_len, 12 + 48 * 32 * 2, "whole");
    fetch_round(4000);
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"small\"", "the same box revalidates with its ETag");

    int fetches = fake_https_call_count();
    s_box_width = 320;
    s_box_height = 480;
    fetch_round(300);
    hp_eq_int(fake_https_call_count(), fetches + 1, "a rotated box is asked for at once");
    hp_check(asked_for("?w=320&h=480&"), "at its new size (was %s)", fake_https_last_url());
    hp_check(!fake_https_last_header(), "with no If-None-Match from the other size");

    fake_https_etag("\"tall\"");   /* a new frame: the fetch below is a 200 bringing its ETag */
    hp_advance_ms(4000);
    hp_tick();                      /* asked for at 320x480; the worker has not run it */
    s_box_width = 480;
    s_box_height = 320;
    hp_tick();
    hp_settle(1000);
    hp_tick();                      /* the 320x480 answer comes back after the box changed */
    fetch_round(300);
    hp_check(asked_for("?w=480&h=320&"), "a box that changed mid-fetch is asked for again (was %s)", fake_https_last_url());
    hp_check(!fake_https_last_header(), "without the ETag the old size's answer brought");

    static const struct { uint16_t width, height; const char *query; } bounds[] = {
        { 4000, 100, "?w=2048&h=100&" }, { 2048, 2048, "?w=1024&h=1024&" }, { 1100, 1000, "?w=550&h=500&" },
        { 0, 0, "?w=1&h=1&" },
    };
    for (size_t row = 0; row < sizeof bounds / sizeof bounds[0]; row++) {
        s_box_width = bounds[row].width;
        s_box_height = bounds[row].height;
        fetch_round(300);
        hp_check(asked_for(bounds[row].query), "a %ux%u box is asked for in bounds as %s (was %s)",
                 bounds[row].width, bounds[row].height, bounds[row].query, fake_https_last_url());
    }
    s_box_width = 480;
    s_box_height = 320;
    s_src = "https://ha.local:8123/api/lumilang/camera/tok6?v=1";
    fetch_round(300);
    hp_check(asked_for("/tok6?v=1&w=480&h=320&"), "a link with a query gains the size after '&' (was %s)",
             fake_https_last_url());

    int reports = published();      /* its passes ask for the next frame: before the 400 is set up */
    puts = s_puts;
    fake_https_reply_of_size("/api/lumilang/camera/", 0);
    fake_https_status(400);
    fetch_round(4000);
    hp_eq_int(s_puts, puts, "a 400 puts nothing: the frame on the glass stays");
    hp_eq_int(published(), reports + 1, "and is reported");
    hp_check(strstr(last(), "\"what\":\"image\",\"why\":\"query\"") != NULL, "as a refused query (was %s)", last());
    fetches = fake_https_call_count();
    reports = published();
    fetch_round(4000);
    hp_eq_int(fake_https_call_count(), fetches, "the same ask is not repeated soon");
    fetch_round(60000);
    hp_eq_int(fake_https_call_count(), fetches + 1, "but after a minute");
    hp_eq_int(published(), reports, "and its next 400 is only counted");
    s_slot = 0;
    fetch_round(20000);
}

/* A camera link is fetched on the worker, the next frame once the last is drawn: no fixed interval, one fetch in
 * flight, a Retry-After honoured on any answer, a wait that doubles after an answer with no new frame and no
 * Retry-After, and the slot waiting longest fetched first. @req PLG-95 */
static void camera_pace(void)
{
    fake_https_reset();             /* the fake holds eight rules */
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"p1\"");
    s_slot = 13;
    s_src = "https://ha.local:8123/api/lumilang/camera/tokP";
    int calls = fake_https_call_count(), puts = s_puts;
    fetch_round(0);
    hp_eq_int(s_puts, puts + 1, "the first frame is drawn");
    fake_https_etag("\"p2\"");
    fetch_round(0);
    hp_eq_int(fake_https_call_count(), calls + 2, "the next is asked for once it is drawn, with no wait");
    hp_eq_int(s_puts, puts + 2, "and a new frame is drawn");

    fake_https_etag("\"p3\"");
    hp_tick();                      /* submitted; the worker has not run it */
    for (int tick = 0; tick < 50; tick++) hp_tick();   /* many passes, the answer still out */
    hp_settle(1000);
    hp_eq_int(fake_https_call_count(), calls + 3, "one fetch is in flight however long it takes");
    hp_tick();                      /* taken and put: the next waits for this pass to draw it */
    hp_settle(1000);
    hp_eq_int(fake_https_call_count(), calls + 3, "nothing is asked for in the tick that took a frame");

    fake_https_retry_after(5);
    fetch_round(0);                 /* the same frame: a 304 that says when to ask again */
    hp_eq_int(fake_https_call_count(), calls + 4, "an unchanged frame is revalidated at once");
    fetch_round(4900);
    hp_eq_int(fake_https_call_count(), calls + 4, "and Retry-After: 5 holds the next ask");
    fetch_round(100);
    hp_eq_int(fake_https_call_count(), calls + 5, "for five seconds");
    fake_https_etag("\"p5\"");
    puts = s_puts;
    fetch_round(5000);
    hp_eq_int(s_puts, puts + 1, "a new frame that names Retry-After is drawn");
    fetch_round(4900);
    hp_eq_int(fake_https_call_count(), calls + 6, "and the next is asked for no sooner than it says");

    fake_https_reply_of_size("/api/lumilang/camera/", 0);
    fake_https_status(429);
    fake_https_retry_after(10);
    fetch_round(5000);
    hp_eq_int(fake_https_call_count(), calls + 7, "a busy server answers 429");
    fetch_round(9900);
    hp_eq_int(fake_https_call_count(), calls + 7, "and its Retry-After slows the panel down");
    fetch_round(100);
    hp_eq_int(fake_https_call_count(), calls + 8, "to what it asked for");

    fake_https_reply_of_size("/api/lumilang/camera/", 0);
    fake_https_status(503);
    fetch_round(10000);             /* 503 with no Retry-After: 0.5 s, then 1 s */
    static const int waits[] = { 500, 1000, 2000 };
    for (size_t step = 0; step < sizeof waits / sizeof waits[0]; step++) {
        int before = fake_https_call_count();
        fetch_round(waits[step] - 100);
        hp_check(fake_https_call_count() == before, "a failure with no Retry-After waits %d ms", waits[step]);
        fetch_round(100);
        hp_eq_int(fake_https_call_count(), before + 1, "then asks again, the wait doubling");
    }

    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"p4\"");
    fetch_round(60000);
    s_slots_n = 2;                  /* slot 14 has never been asked for: it goes first */
    fetch_round(0);
    hp_check(!fake_https_last_header() || !*fake_https_last_header(), "the slot waiting longest is fetched first");
    fetch_round(0);
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"p4\"", "then the other, so neither starves");
    s_slots_n = 1;
    s_slot = 0;
    fetch_round(20000);
    fake_https_reset();             /* the fake holds eight rules */
}

/* A link that changes while a fetch is out is fetched soon after that answer, whatever wait the answer asks for. @req PLG-95 */
static void camera_changed_while_out(void)
{
    static const struct { int status, retry_after; size_t bytes, room; const char *answer; } cases[] = {
        { 304, 20, 0, SIZE_MAX, "a 304 with Retry-After" },
        { 503, 60, 0, SIZE_MAX, "a 503 with Retry-After" },
        { 200, 60, 12 + 96 * 96 * 2, SIZE_MAX, "a new frame with Retry-After" },
        { 400, -1, 0, SIZE_MAX, "a refused query" },
        { 200, -1, 12 + 96 * 96 * 2, 0, "a frame that found no room" },
    };
    for (size_t case_index = 0; case_index < sizeof cases / sizeof cases[0]; case_index++) {
        fake_https_reset();
        fake_https_reply_of_size("/api/lumilang/camera/", cases[case_index].bytes);
        fake_https_status(cases[case_index].status);
        if (cases[case_index].retry_after >= 0) fake_https_retry_after(cases[case_index].retry_after);
        s_slot = 20 + (uint32_t) case_index;
        s_src = "https://ha.local:8123/api/lumilang/camera/old";
        int calls = fake_https_call_count();
        hp_tick();                  /* submitted; the worker has not run it */
        s_src = "https://ha.local:8123/api/lumilang/camera/new";
        hp_tick();                  /* the change is seen while the fetch is out */
        s_room = cases[case_index].room;
        hp_settle(1000);
        hp_tick();
        s_room = SIZE_MAX;
        fetch_round(150);
        hp_check(fake_https_call_count() == calls + 1, "after %s the change gap is waited", cases[case_index].answer);
        fetch_round(100);
        hp_check(fake_https_call_count() == calls + 2, "after %s the new link is asked for", cases[case_index].answer);
        s_slot = 0;
        fetch_round(70000);
    }
    fake_https_reset();
}

/* A frame the box can bring with no room for it is not asked for, and is reported; one the renderer refuses is
 * reported; with no room for a second frame the one on the glass takes the next. @req PLG-95 */
static void camera_room(void)
{
    fake_https_etag("\"v2\"");
    s_room = 1000;
    int reports = published(), calls_before_room = fake_https_call_count();
    fetch_round(60000);
    int calls_before_backoff = fake_https_call_count();
    hp_eq_int(calls_before_backoff, calls_before_room, "a frame the box can bring with no room for it is not asked for");
    hp_eq_int(s_puts, 1, "nor put");
    hp_check(published() > reports && strstr(last(), "\"what\":\"image\",\"why\":\"no_room\",\"bytes\":18444"),
             "and is reported, naming its bytes (was %s)", last());
    s_room = SIZE_MAX;
    fetch_round(5000);
    hp_eq_int(fake_https_call_count(), calls_before_backoff, "and not asked for again for a minute");
    s_put_refuses = true;
    fetch_round(60000);
    hp_check(strstr(last(), "\"why\":\"header\"") != NULL, "a frame the renderer refuses is reported too");
    s_put_refuses = false;

    /* A frame larger than its box (a server that ignores the size) passes the check and is refused by its length. */
    reports = published();
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 100 * 100 * 2);
    s_room = 19000;
    int calls = fake_https_call_count();
    fetch_round(60000);
    hp_eq_int(fake_https_call_count(), calls + 1, "a frame whose box fits is asked for");
    hp_check(published() > reports && strstr(last(), "\"why\":\"no_room\",\"bytes\":20012"),
             "and one longer than the room is refused by its length (was %s)", last());
    fetch_round(5000);
    hp_eq_int(fake_https_call_count(), calls + 1, "and not asked for again for a minute");
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    s_room = SIZE_MAX;

    /* No room for a second frame: the one on the glass is written in place. */
    s_lent_len = 12 + 96 * 96 * 2;
    s_lent = malloc(s_lent_len);
    s_room = 1000;
    fake_https_etag("\"v3\"");
    int puts = s_puts;
    fetch_round(60000);
    hp_eq_int(s_puts, puts + 1, "with no room for a second frame, the one on the glass takes the next");
    hp_eq_int(s_lent_back, 1, "and is given back through put");
    fetch_round(5000);
    hp_eq_int(s_lent_back, 2, "a 304 gives the lent frame back unused");
    lent_frames_come_back();
    s_room = SIZE_MAX;
    free(s_lent);
    s_lent = NULL;

}

/* A live link (`stand=N`) keeps its picture while frames or 304s confirm it, and loses it N seconds after the last one:
 * a server that fails, one that cannot be reached, and a link that turns into one without `stand`. A link without it
 * (cover art) keeps its picture. @req PLG-95 */
static void camera_live(void)
{
    static const char *const live = "https://ha.local:8123/api/lumilang/camera/live?stand=30";
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"l1\"");
    s_box_width = s_box_height = 96;
    s_lent_len = 12 + 96 * 96 * 2;
    s_lent = malloc(s_lent_len);   /* the frame on the glass */
    s_slot = 40;
    s_src = live;
    fetch_round(0);
    for (int round = 0; round < 12; round++) fetch_round(10000);   /* two minutes of 304 */
    int puts = s_puts;
    fetch_round(29000);
    hp_eq_int(s_puts, puts, "a picture the server keeps confirming stays");

    static const struct { int status; const char *how; } outages[] = { { 503, "a failing source" }, { 0, "no server" } };
    for (size_t outage = 0; outage < 2; outage++) {
        fake_https_reset();
        fake_https_reply_of_size("/api/lumilang/camera/", 0);
        if (outages[outage].status) fake_https_status(outages[outage].status);
        else fake_https_fail("/api/lumilang/camera/", ESP_FAIL);
        puts = s_puts;
        fetch_round(1000);
        fetch_round(25000);
        hp_check(s_puts == puts, "%s: the picture stands for a while", outages[outage].how);
        fetch_round(5000);
        hp_check(s_puts == puts + 1 && s_put_len == 0, "%s: then it leaves the glass", outages[outage].how);
        fetch_round(70000);
        hp_check(s_puts == puts + 1, "%s: once", outages[outage].how);
        fake_https_reset();
        fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
        fake_https_etag("\"l1\"");
        fetch_round(70000);
        hp_check(s_puts == puts + 2 && s_put_len > 0, "%s: a new frame brings it back", outages[outage].how);
        hp_check(!fake_https_last_header() || !*fake_https_last_header(), "asked for whole");
    }

    s_src = "https://ha.local:8123/api/lumilang/camera/art";
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 0);
    fake_https_status(503);
    puts = s_puts;
    fetch_round(1000);
    fetch_round(30000);
    hp_check(s_puts == puts + 1 && s_put_len == 0, "a live frame left under another link still expires");
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fetch_round(70000);
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 0);
    fake_https_status(503);
    puts = s_puts;
    for (int round = 0; round < 20; round++) fetch_round(60000);
    hp_eq_int(s_puts, puts, "a picture from a link without stand stays");

    s_slot = 0;
    fetch_round(70000);
    free(s_lent);
    s_lent = NULL;
    s_loans = 0;
    fake_https_reset();
    s_box_width = 480;
    s_box_height = 320;
}

/* The age the state gives `key`.secondsSinceUpdate, -99 when it has none. */
static int age(const char *key)
{
    char name[64];
    snprintf(name, sizeof name, "%s.secondsSinceUpdate", key);
    const char *text = hp_state_str(name);
    return text ? atoi(text) : -99;
}

/* A server that answers the camera with a frame of a `w` x `h` box, or with `status`, or not at all (-1). */
static void camera_answers(int status, unsigned side)
{
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", status ? 0 : 12 + side * side * 2);
    if (status < 0) fake_https_fail("/api/lumilang/camera/", ESP_FAIL);
    else if (status) fake_https_status(status);
    else fake_https_etag("\"s1\"");
}

/* The key `door`'s age rises while the server answers `status` (-1: not at all), and is young again after. */
static void since_outage(int status, const char *how)
{
    camera_answers(status, 16);
    int before = age("door");
    for (int round = 0; round < 4; round++) fetch_round(10000);
    hp_check(age("door") >= before + 40, "%s: the age rises (%d)", how, age("door"));
    hp_check(hp_state_str("door") != NULL, "the link is still held");
    camera_answers(0, 16);
    fetch_round(70000);
    fetch_round(1000);
    hp_check(age("door") >= 0 && age("door") <= 2, "%s: back to zero on recovery (%d)", how, age("door"));
}

/* Two keys on one link with no picture of it are one check, and a long text in one read key leaves the other's link
 * read. Starts and ends with `door` holding `link` and `yard` a link without stand. @req PLG-95 */
static void since_two_keys(const char *link)
{
    char state[256];
    int calls;
    snprintf(state, sizeof state, "{\"yard\":\"%s\"}", link);
    fake_mqtt_deliver(TOPIC("patch"), state);
    pass();
    for (int round = 0; round < 12; round++) fetch_round(5000);   /* past any wait either key was left in */
    calls = fake_https_call_count();
    for (int round = 0; round < 20; round++) fetch_round(100);
    hp_check(fake_https_call_count() <= calls + 1, "one link, one check every five seconds (%d in 2 s)",
             fake_https_call_count() - calls);
    hp_check(age("door") <= 10 && age("yard") <= 10, "and both keys have its age (%d, %d)", age("door"), age("yard"));

    char long_text[700];
    memset(long_text, 'x', 600);
    long_text[600] = '\0';
    char long_state[1024];
    snprintf(long_state, sizeof long_state, "{\"yard\":\"%s\",\"door\":\"%s&v=2\"}", long_text, link);
    fake_mqtt_deliver(TOPIC("patch"), long_state);
    pass();
    for (int round = 0; round < 3; round++) fetch_round(5000);
    hp_check(strstr(fake_https_last_url(), "&v=2&") != NULL, "a long text in one read key leaves the others' links read (%s)",
             fake_https_last_url());
    snprintf(state, sizeof state, "{\"yard\":\"https://ha.local/art\",\"door\":\"%s\"}", link);
    fake_mqtt_deliver(TOPIC("patch"), state);
    pass();
    for (int round = 0; round < 3; round++) fetch_round(5000);
}

/* `<key>.secondsSinceUpdate`: -1 before the first answer, then the seconds since the last frame or 304, whether the
 * picture is on the glass (its own fetches say) or not (the panel asks the link itself, small, and draws nothing); it
 * counts on through a failing source, no server and a link taken away. Kept only for the keys a document reads, in any
 * spelling a component writes. @req PLG-95 */
static void camera_since(void)
{
    static const char *const link = "https://ha.local:8123/api/lumilang/camera/since?stand=30";
    static const char doc[] =
        "{\"lumilang\":1,\"id\":\"since\",\"components\":{\"c\":{\"root\":{\"type\":\"label\","
        "\"text\":\"{/yard.secondsSinceUpdate}\"}}},\"root\":{\"type\":\"col\",\"children\":["
        "{\"type\":\"label\",\"hidden\":\"{door.secondsSinceUpdate < 10}\",\"text\":\"old\"},"
        "{\"type\":\"label\",\"text\":\"{cams.gate.secondsSinceUpdate}s\"}]}}";
    char state[256];
    s_slot = 0;   /* no picture on the glass */
    s_src = link;
    camera_answers(503, 16);
    fake_mqtt_deliver(TOPIC("doc"), doc);
    snprintf(state, sizeof state, "{\"door\":\"%s\",\"yard\":\"https://ha.local/art\"}", link);
    fake_mqtt_deliver(TOPIC("state"), state);
    pass();
    fetch_round(1000);
    hp_eq_int(age("door"), -1, "-1 before a first answer");
    hp_eq_int(age("yard"), -1, "-1 for a link without stand, read inside a component as /key");
    hp_eq_int(age("cams.gate"), -1, "-1 for a key the state does not hold");

    camera_answers(0, 16);
    int puts = s_puts;
    fetch_round(70000);
    fetch_round(1000);
    hp_check(age("door") >= 0 && age("door") <= 2, "a check confirms a picture that is not on the glass (%d)", age("door"));
    hp_check(s_puts == puts, "and draws nothing");
    hp_check(fake_https_last_url() && strstr(fake_https_last_url(), "&w=16&h=16&"), "asked small (%s)",
             fake_https_last_url());
    for (int round = 0; round < 12; round++) fetch_round(5000);
    hp_check(age("door") <= 6, "304s keep it young (%d)", age("door"));
    int calls = fake_https_call_count();
    fetch_round(1000);
    hp_check(fake_https_call_count() == calls, "no sooner than every five seconds");

    since_two_keys(link);

    since_outage(503, "a failing source");
    since_outage(-1, "no server");

    fake_mqtt_deliver(TOPIC("patch"), "{\"door\":\"\"}");   /* what the server says of a failing camera */
    pass();
    calls = fake_https_call_count();
    for (int round = 0; round < 3; round++) fetch_round(10000);
    hp_check(age("door") >= 30 && fake_https_call_count() == calls, "a link taken away: counting, nothing asked (%d)",
             age("door"));

    snprintf(state, sizeof state, "{\"door\":\"%s\"}", link);   /* shown: its own fetches say */
    s_slot = 60;
    s_box_width = s_box_height = 96;
    camera_answers(0, 96);
    fake_mqtt_deliver(TOPIC("patch"), state);
    pass();
    for (int round = 0; round < 6; round++) fetch_round(5000);
    hp_check(age("door") <= 6 && strstr(fake_https_last_url(), "&w=96&h=96&"), "a shown picture confirms it (%d, %s)",
             age("door"), fake_https_last_url());
    s_slot = 0;   /* and hidden again */
    camera_answers(0, 16);
    fetch_round(20000);
    fetch_round(1000);
    hp_check(age("door") <= 2 && strstr(fake_https_last_url(), "&w=16&h=16&"), "hidden again, checked again (%d)",
             age("door"));

    snprintf(state, sizeof state, "{\"gate\":\"%s\"}", link);
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/lumilang/state/cams", state);
    pass();
    for (int round = 0; round < 4; round++) fetch_round(5000);
    hp_check(age("cams.gate") >= 0 && age("cams.gate") <= 25 && age("cams.gate") == age("door"),
             "a named source's camera has the link's age (%d, %d)", age("cams.gate"), age("door"));
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/lumilang/state/cams", "");

    fake_mqtt_deliver(TOPIC("doc"), PAGE);   /* a document that reads none */
    fake_mqtt_deliver(TOPIC("state"), state);
    snprintf(state, sizeof state, "{\"door\":\"%s\"}", link);
    fake_mqtt_deliver(TOPIC("state"), state);
    pass();
    calls = fake_https_call_count();
    for (int round = 0; round < 4; round++) fetch_round(10000);
    hp_check(age("door") == -99 && fake_https_call_count() == calls, "no key and no checks unless the document reads it");

    fake_mqtt_deliver(TOPIC("doc"), "");
    fake_mqtt_deliver(TOPIC("state"), "");
    pass();
    fake_https_reset();
    s_box_width = 480;
    s_box_height = 320;
}

/* An unchanged frame costs a 304 and no put, keyed by the slot so a rotated link revalidates too; a frame with no
 * room is refused before its fetch starts, and one the renderer refuses is reported. @req PLG-95 */
static void camera_frames(void)
{
    plug_set_image_ops(&t_ops);
    s_box_width = s_box_height = 96;   /* the frames below fill their box: the frame on the glass can take the next */
    fake_tcp_resolves("ha.local", "192.168.1.20");
    fake_https_reply_of_size("/api/lumilang/camera/", 12 + 96 * 96 * 2);
    fake_https_etag("\"v1\"");
    s_slot = 7;
    s_src = "https://ha.local:8123/api/lumilang/camera/tok1";
    fetch_round(0);
    hp_eq_int(s_puts, 1, "a linked slot's first frame is fetched and put");
    hp_eq_int((long) s_put_len, 12 + 96 * 96 * 2, "whole");
    hp_check(fake_https_last_header() == NULL || !*fake_https_last_header(), "with no If-None-Match the first time");

    int asked = fake_https_call_count();
    fetch_round(1000);
    hp_eq_int(fake_https_call_count(), asked + 1, "the next is asked for at once");
    hp_eq_int(s_puts, 1, "and the same frame is a 304, not put");
    fetch_round(4000);
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"v1\"", "then revalidated with the frame's ETag");
    hp_eq_int(s_puts, 1, "and a 304 is neither put nor drawn");

    s_src = "https://ha.local:8123/api/lumilang/camera/tok2";
    fetch_round(5000);
    hp_check(strstr(fake_https_last_url(), "tok2") != NULL, "a rotated link is the one fetched");
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"v1\"", "revalidated with the slot's ETag, not the link's");

    /* A link that changes (a new view, a rotation) is fetched at once, still with the slot's ETag. */
    int fetches = fake_https_call_count();
    s_src = "https://ha.local:8123/api/lumilang/camera/tok3?v=2";
    fetch_round(300);
    hp_eq_int(fake_https_call_count(), fetches + 1, "a changed link is fetched soon, whatever wait it was in");
    hp_check(strstr(fake_https_last_url(), "tok3") != NULL, "and it is the new link");
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"v1\"", "with the slot's ETag, so an unchanged frame is a 304");
    fetches = fake_https_call_count();
    int publishes = fake_mqtt_publish_count();   /* not published(): its passes would move the change gap */
    s_src = "https://ha.local:8123/api/lumilang/camera/tok3?v=3";
    hp_advance_ms(50);
    hp_tick();
    s_src = "https://ha.local:8123/api/lumilang/camera/tok3?v=4";
    hp_advance_ms(50);
    hp_tick();
    hp_eq_int(fake_https_call_count(), fetches, "two changes inside the change gap wait");
    fetch_round(200);
    hp_eq_int(fake_https_call_count(), fetches + 1, "and fold into one fetch of the latest link");
    hp_check(strstr(fake_https_last_url(), "v=4") != NULL, "the latest");
    fetch_round(10000);
    hp_check(strstr(last(), "\"t\":\"folded\",\"what\":\"image\",\"links\":1") != NULL, "a folded change is reported, counted");
    hp_eq_int(published(), publishes + 2, "at the first fold at once, then at most every ten seconds");

    camera_room();
    /* More linked images than slots: the glass says so once, and the first four keep fetching. */
    publishes = published();
    s_slots_n = 6;
    fetch_round(5000);
    hp_check(published() > publishes && strstr(last(), "\"what\":\"image\",\"why\":\"slots\",\"bytes\":6"),
             "six linked images on a four-slot glass are reported");
    publishes = published();
    fetch_round(5000);
    hp_eq_int(published(), publishes, "once");
    s_slots_n = 1;
    fetch_round(5000);

    s_slot = 0;
    int calls = fake_https_call_count();
    fetch_round(20000);
    hp_eq_int(fake_https_call_count(), calls, "a slot gone from the glass is not fetched");
    camera_pace();
    camera_changed_while_out();
    s_box_width = 480;
    s_box_height = 320;
    link_addresses();
    camera_sizes();
    camera_live();
    camera_since();
    plug_set_image_ops(NULL);
}

/* The core's theme hook, recorded: what it was handed, and a report back. */
static char s_theme_seen[256];
static int s_themes;

static bool keep_text(void *ctx, const char *p, size_t n)
{
    (void) ctx;
    strncat(s_theme_seen, p, n < sizeof s_theme_seen - strlen(s_theme_seen) - 1 ? n
            : sizeof s_theme_seen - strlen(s_theme_seen) - 1);
    return true;
}

static bool fake_theme(plug_doc_t *msg, char *report, size_t n)
{
    s_themes++;
    s_theme_seen[0] = '\0';
    if (msg) plug_doc_json(msg, keep_text, NULL);
    plug_doc_free(msg);
    snprintf(report, n, "{\"theme\":\"t\",\"seen\":%d}", s_themes);
    return true;
}

/* A theme goes to the core and what it did comes back retained; a cleared
 * retain is the panel's own theme; one that is not JSON never reaches it. */
static void theme(void)
{
    int retain = 0;
    plug_set_theme(fake_theme);
    fake_mqtt_deliver(TOPIC("theme"), "{\"seed\":\"#03a9f4\",\"mode\":\"dark\"}");
    pass();
    hp_check(s_themes == 1 && strstr(s_theme_seen, "#03a9f4"), "a theme reaches the core whole (was: %s)", s_theme_seen);
    handed_off();
    const char *said = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/lumilang/theme", NULL, &retain);
    hp_check(said && !strcmp(said, "{\"theme\":\"t\",\"seen\":1}") && retain, "and what it did goes up retained");
    fake_mqtt_deliver(TOPIC("theme"), "");
    pass();
    hp_check(s_themes == 2 && !s_theme_seen[0], "a cleared retain hands the core no theme");
    fake_mqtt_deliver(TOPIC("theme"), "not json");
    pass();
    hp_check(s_themes == 2 && strstr(last(), "\"what\":\"theme\",\"why\":\"parse\""),
             "a theme that is not JSON is refused before the core sees it");
    plug_set_theme(NULL);
    fake_mqtt_deliver(TOPIC("theme"), "{}");
    pass();
    handed_off();
    said = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/lumilang/theme", NULL, NULL);
    hp_check(said && strstr(said, "no theme here"), "an image with no theme says so");
}

/* The server's time, sent live with the zone, reaches the clock; one before 2020, from 2100 on or not a number is
 * refused and the clock keeps what it had. @req HA-40 */
static void server_time(void)
{
    fake_captime_provide_server();
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time",
                      "{\"tz\":\"UTC\",\"posix\":\"UTC0\",\"utc\":1766664000.25}");
    pass();
    hp_check(fake_captime_server_seconds() == 1766664000LL, "the server's time reaches the clock, in whole seconds");
    hp_eq_str(fake_captime_zone(), "UTC0", "and the zone with it");
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", "{\"utc\":1766667600}");
    pass();
    hp_check(fake_captime_server_seconds() == 1766667600LL, "a time alone, no zone, is taken");
    static const char *const refused[] = {"{\"posix\":\"UTC0\",\"utc\":1546300800}", "{\"utc\":4102444800}",
                                          "{\"utc\":\"1766664000\"}", "{\"utc\":1e400}", "{\"utc\":-1}",
                                          "{\"utc\":18446744073709551617}"};
    for (size_t index = 0; index < sizeof refused / sizeof *refused; index++) {
        fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", refused[index]);
        pass();
        hp_check(strstr(last(), "\"what\":\"time\",\"why\":\"utc\"") != NULL, "%s is refused (was: %s)", refused[index], last());
        hp_check(fake_captime_server_seconds() == 1766667600LL, "and the clock keeps its time");
    }
}

/* The zone Home Assistant publishes reaches the panel's clock; a message without one is refused. @req HA-40 */
static void time_zone(void)
{
    fake_captime_provide_zone();
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", "{\"tz\":\"Europe/Berlin\",\"posix\":\"CET-1CEST,M3.5.0,M10.5.0/3\"}");
    pass();
    hp_eq_str(fake_captime_zone(), "CET-1CEST,M3.5.0,M10.5.0/3", "the zone's POSIX rule reaches the clock");
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", "{\"tz\":\"Europe/Berlin\"}");
    pass();
    hp_check(strstr(last(), "\"what\":\"time\",\"why\":\"zone\"") != NULL, "a zone message with no rule is refused (was: %s)", last());
    hp_eq_str(fake_captime_zone(), "CET-1CEST,M3.5.0,M10.5.0/3", "and the zone stays");
    static const char *const refused[] = {"{\"posix\":\"UTC0\"", "{\"posix\":7}", "{\"posix\":\"UTC0\",}", "\"UTC0\""};
    for (size_t index = 0; index < sizeof refused / sizeof *refused; index++) {
        fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", refused[index]);
        pass();
        hp_eq_str(fake_captime_zone(), "CET-1CEST,M3.5.0,M10.5.0/3", "a zone message cut short, mistyped or malformed is refused");
    }
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", "{\"posix\":\"EST5\",\"posix\":\"UTC0\"} and more");
    pass();
    hp_eq_str(fake_captime_zone(), "EST5", "a rule named twice is its first, and bytes after the message are not read");   /* @req PLG-133 */
    server_time();
}

/* The placeholder is the setup screen: one layout, its words following the
 * link. @req WEB-16 */
static void setup_is(const char *icon, const char *title, const char *detail_has, const char *what)
{
    hp_advance_ms(1000);                  /* mqtt-link asks the network at most once a second */
    pass();
    hp_eq_str(hp_state_str("sys_icon"), icon, what);
    hp_eq_str(hp_state_str("sys_title"), title, what);
    const char *d = hp_state_str("sys_detail");
    hp_check(d && strstr(d, detail_has) != NULL, "%s: the line says \"%s\" (was: %s)", what, detail_has,
             d ? d : "(none)");
}

/* Connected, nothing from Home Assistant yet: the demo, silent; its first message moves the words and `page`. @req PLG-106 */
static void demo(void)
{
    hp_check(strstr(hp_doc(), "remote.demo") != NULL, "connected with no document: the demo");
    hp_eq_str(hp_state_str("sys_title"), "Waiting for approval", "while Home Assistant has not added this panel");
    hp_eq_str(hp_state_str("page"), "0", "on its status page");
    hp_eq_str(hp_state_str("sp"), "21.5", "with the demo's own values");
    int sent = published();
    const plug_entry_t *remote = plug_find("lumilang-remote");
    hp_emit("tap.next");
    remote->api->event_value("drag", "sp", 22);
    hp_eq_int(published(), sent, "nothing the demo is tapped with is published");
    fake_captime_provide_zone();
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/config/time", "{\"tz\":\"UTC\",\"posix\":\"UTC0\"}");
    pass();
    hp_eq_str(hp_state_str("sys_title"), "Nothing to show yet", "once Home Assistant has spoken to it");
    hp_eq_str(hp_state_str("page"), "-1", "and the status page is asked for again");
    hp_check(strstr(hp_doc(), "remote.demo") != NULL, "the demo stays up");
}

static void setup_screens(void)
{
    fake_mqtt_disconnect();
    setup_is("mdi:home-assistant", "Connecting to Home Assistant…", "", "a drop with the network up");
    hp_check(strstr(hp_doc(), "remote.wait") != NULL, "off the broker: the setup screen, no demo");
    hp_check(strstr(hp_state(), "\"sys_more\":0") != NULL, "with no line under it, the line is hidden");
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    setup_is("mdi:wifi-off", "No Wi-Fi", "Retrying", "the network gone after it was there");
    fake_tcp_set_up(ESP_OK);
    fake_mqtt_refuse(5);
    setup_is("mdi:alert-circle", "Home Assistant refused this panel",
             "Wrong username or password. In Home Assistant, open Displays", "a refusal names its reason and the way out");
    hp_check(strstr(hp_state(), "\"sys_more\":1") != NULL, "and the line under it shows");
    fake_mqtt_connect();
    setup_is("mdi:check-network-outline", "Nothing to show yet", "give this panel a screen", "up with no document yet");
    hp_check(strstr(hp_doc(), "remote.demo") != NULL, "and back on the broker, the demo");
    hp_eq_str(hp_state_str("sys_id"), FAKE_IDENT_ID, "and names this panel under it");
}

static bool refuse_older(const char *json)
{
    return strstr(json, "\"~n\":3") == NULL;   /* a script standing in for the core's per-key record */
}

/* @req SEC-40 @req WEB-16: a document from a server that refuses the panel does not stay up looking alive. */
static void refused_under_a_document(void)
{
    fake_mqtt_deliver(TOPIC("doc"), PAGE);
    pass();
    hp_check(strstr(hp_doc(), "remote.wait") == NULL, "a document is up");
    fake_mqtt_disconnect();
    fake_mqtt_refuse(5);
    pass();
    hp_check(strstr(hp_doc(), "remote.wait") == NULL, "a refusal at first leaves it");
    for (int second = 0; second < 32; second++) {
        pass();
    }
    hp_check(strstr(hp_doc(), "remote.wait") != NULL, "one that lasts puts the setup screen up");
    hp_eq_str(hp_state_str("sys_title"), "Home Assistant refused this panel", "which says so");
    fake_mqtt_connect();
    fake_mqtt_deliver(TOPIC("doc"), "");
    pass();
}

/* PRO-7: a message the core refuses never reaches the state, and a shared key's emit carries its stamp. */
static void stamps(void)
{
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"s\",\"page\":1}");
    pass();
    hp_stamp_script(refuse_older, 7);
    fake_mqtt_deliver(TOPIC("patch"), "{\"page\":0,\"~o\":\"h\",\"~n\":3}");
    pass();
    hp_eq_str(hp_state_str("page"), "1", "a patch the stamp rule drops is not folded into the state");
    fake_mqtt_deliver(TOPIC("patch"), "{\"page\":2,\"~o\":\"h\",\"~n\":4}");
    pass();
    hp_eq_str(hp_state_str("page"), "2", "and a newer one is");
    const plug_entry_t *fr = plug_find("lumilang-remote");
    fr->api->event_value("page.next", "page", 2);
    hp_check(strstr(last(), "\"from\":\"page\",\"value\":2,\"o\":\"p\",\"n\":7") != NULL,
             "a shared key's emit carries the panel's origin and counter");
    hp_stamp_script(NULL, 0);
    fr->api->event_value("page.next", "page", 2);
    hp_check(strstr(last(), "\"o\":") == NULL, "any other emit carries neither");
}

/* HA-95: Home Assistant retains the whole state after each patch, for a panel that reconnects, and opens both with one
 * `~r`. A live panel that took every patch since it last read a state whole does not read that state: a body that is
 * no JSON after its `~r` is not refused, because no byte of it is parsed. Anything else is read whole. */
static void revisions(void)
{
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\": 4, \"n\": \"four\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "four", "a state that starts a chain is read whole");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\": 5, \"n\": \"five\"}");
    int reports = published();
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\": 5, no json follows");
    hp_eq_int(published(), reports, "the state after a one-key patch it took is not read");
    pass();
    hp_eq_str(hp_state_str("n"), "five", "and the patch is what the glass shows");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":6,\"n\":\"six\"}");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":6,\"n\":\"stale\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "six", "nor the next one down the chain");

    fake_mqtt_deliver_retained(TOPIC("state"), "{\"~r\":6,\"n\":\"replay\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "replay", "a replay is read whole though it names the revision held (a reconnect)");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":8,\"n\":\"eight\"}");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":8,\"n\":\"whole\",\"lost\":7}");
    pass();
    hp_eq_str(hp_state_str("lost"), "7", "a patch past a gap: the state after it is read whole");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":9,\"n\":");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":9,\"n\":\"nine\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "nine", "a refused patch: the state after it is read whole");
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"bare\"}");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":10,\"n\":\"ten\"}");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":10,\"n\":\"ten, whole\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "ten, whole", "a state without one: the next patch's state is read whole");
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":11,\"n\":\"eleven\"}");
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"plain\"}");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":11,\"n\":\"eleven, whole\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "eleven, whole", "a patch without one breaks the chain too");

    /* The UI task cannot merge a patch into 6 KB of state: it asks the broker for the retained copy, read whole. */
    static char big[7000];
    size_t n = (size_t) snprintf(big, sizeof big, "{\"~r\":20,\"n\":\"big\",\"pad\":\"");
    memset(big + n, 'p', 6000);
    snprintf(big + n + 6000, sizeof big - n - 6000, "\"}");
    in_pieces(TOPIC("state"), big, 640);
    pass();
    int unsubs = unsubscribed(), subs = subscribed();
    fake_mqtt_deliver(TOPIC("patch"), "{\"~r\":21,\"n\":\"small\"}");
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 3000;
    pass();
    fake_heap_internal_free = SIZE_MAX;
    hp_check(unsubscribed() > unsubs && subscribed() >= subs + 2,
             "a patch the UI task could not merge asks for the state and the patches again");
    fake_mqtt_deliver(TOPIC("state"), "{\"~r\":21,\"n\":\"skipped\"}");
    fake_mqtt_deliver_retained(TOPIC("state"), "{\"~r\":21,\"n\":\"healed\"}");
    pass();
    hp_eq_str(hp_state_str("n"), "healed", "and the replay puts what it lost on the glass");
}

static void state_messages(void)
{
    stamps();
    revisions();
}

/* @req UI-106: a field's text goes up as a JSON string, escaped, UTF-8 kept; a secret the same, once. */
static void field_texts(void)
{
    const plug_entry_t *remote = plug_find("lumilang-remote");
    remote->api->event_text("wifi.ssid", "ssid", "Caf\xc3\xa9 \"5\"\\", false);
    hp_eq_str(last(), "{\"doc\":\"page\",\"v\":\"wifi.ssid\",\"from\":\"ssid\",\"value\":\"Caf\xc3\xa9 \\\"5\\\"\\\\\"}",
              "a field's text is a quoted, escaped value");
    remote->api->event_text("door.code", "code", "0420", true);
    hp_check(strstr(last(), "\"value\":\"0420\"") != NULL, "a pin keeps its leading zero");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();   /* a panel past its first boot: mqtt-link names it by its ident id */
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    pass();                                   /* mqtt-link starts its client */
    fake_mqtt_connect();
    hp_check(subscribed() >= 4, "doc, state and patch are subscribed with ctrl");
    /* What a server discovers this panel by. @req DEV-18 */
    const char *announce = fake_mqtt_published("disp/" FAKE_IDENT_ID "/up/announce", NULL, NULL);
    hp_check(announce && strstr(announce, "\"remote\":true"),
             "mqtt-link's announce says a remote screen is composed in (was: %s)",
             announce ? announce : "(none)");
    hp_check(announce && !strstr(announce, "\"board\"") && !strstr(announce, "\"display\""),
             "a core that names no board or glass leaves both out (was: %s)",
             announce ? announce : "(none)");

    hp_open("lumilang-remote");
    pass();
    hp_eq_str(hp_state_str("sys_id"), FAKE_IDENT_ID, "naming this panel");
    hp_eq_str(hp_state_str("sys_link"), "up", "and its link");
    demo();
    setup_screens();
    refused_under_a_document();
    const char *head = "{\"lumilang\":1,\"id\":\"page\",";
    int cut = (int) strlen(head);
    fake_mqtt_deliver_fragment(TOPIC("doc"), head, (int) strlen(PAGE), 0);
    fake_mqtt_deliver_fragment(NULL, PAGE + cut, (int) strlen(PAGE), cut);
    fake_mqtt_deliver(TOPIC("state"), "{\"n\":\"one\",\"k\":1}");
    pass();
    hp_eq_str(hp_doc(), PAGE, "a document in two pieces renders whole");
    hp_eq_str(hp_state_str("n"), "one", "with the retained state");
    hp_eq_str(last_topic(), "disp/" FAKE_IDENT_ID "/up/lumilang/report", "and a report");
    hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"page\"") != NULL, "saying it was built");

    state_without_cap();
    fake_mqtt_deliver(TOPIC("patch"), "{\"n\":\"two\",\"k\":null}");
    pass();
    hp_eq_str(hp_state_str("n"), "two", "a patch changes a key");
    hp_check(hp_state_str("k") == NULL, "and null removes one");

    hp_emit("tap.l");
    hp_eq_str(last_topic(), "disp/" FAKE_IDENT_ID "/up/lumilang/emit", "an emit goes up");
    hp_eq_str(last(), "{\"doc\":\"page\",\"v\":\"tap.l\"}", "naming the document and the verb");

    field_texts();

    hp_refuse_next_render();
    fake_mqtt_deliver(TOPIC("doc"), NEXT);
    pass();
    hp_check(strstr(last(), "\"what\":\"doc\",\"why\":\"render\"") != NULL, "a refused render is reported");
    hp_check(strstr(last(), "\"err\":\"ESP_ERR_INVALID_RESPONSE\",\"nodes\":0,\"line\":3}") != NULL, "naming the error and the counts (was: %s)", last());
    hp_eq_str(hp_doc(), PAGE, "and the last good document stays");

    pieces();
    theme();
    time_zone();
    refusals_free_everything();
    state_refusals_free_everything();

    fake_mqtt_deliver(TOPIC("patch"), "not json");
    hp_check(strstr(last(), "\"what\":\"patch\",\"why\":\"parse\"") != NULL, "so is a patch that is not an object");

    /* No copy is kept once rendered: reopened over its own screen it patches;
     * once another screen took the glass, the retained one is asked for. */
    int subs = subscribed();
    hp_open("lumilang-remote");
    hp_check(subscribed() == subs && !strcmp(hp_doc(), NEXT),
             "reopened over its own screen, the document stays up");
    hp_glass_lost();
    hp_open("lumilang-remote");
    hp_check(subscribed() > subs, "reopened after it left the glass, it is asked for again");
    pass();
    hp_check(strstr(hp_doc(), "remote.demo") != NULL, "with the placeholder up meanwhile");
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
    int reports = published();
    fake_mqtt_deliver(TOPIC("state"), "");
    hp_eq_int(published(), reports, "a cleared state retain is an empty state, not a refusal");
    fake_mqtt_deliver(TOPIC("doc"), "");
    pass();
    hp_check(strstr(hp_doc(), "remote.demo") != NULL, "a cleared retain brings the placeholder back");
    camera_frames();
    fake_mqtt_deliver(TOPIC("doc"), PAGE);
    pass();
    state_messages();
    return hp_done("lumilang-remote (plugin)");
}
