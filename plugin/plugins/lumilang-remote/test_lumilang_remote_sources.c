/* @req PLG-151
 * @req PLG-94
 *
 * Named state sources: several publishers on dn/lumilang/state/<name>, each replacing only its own values.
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

#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{cluster.load}\"}}"
#define NEXT "{\"lumilang\":1,\"id\":\"next\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"

extern void (*hp_patch_hook)(const plug_entry_t *app, const char *state_json);   // namecheck: ok the harness's name
static int s_patches;
static void count_patch(const plug_entry_t *app, const char *state_json) { (void) app; (void) state_json; s_patches++; }

static void send(const char *topic, const char *payload)
{
    fake_mqtt_deliver(topic, payload);
    pass();
}

static void holds(const char *key, const char *want, const char *what)
{
    const char *got = hp_state_str(key);
    hp_check(want ? got && !strcmp(got, want) : !got, "%s (%s is %s, wanted %s)", what, key, got ? got : "absent",
             want ? want : "absent");
}

static int published(void)
{
    handed_off();
    return fake_mqtt_publish_count();
}

/* `payload` to `topic` is reported refused as `what` and `why`, once. */
static void refused(const char *topic, const char *payload, const char *what, const char *why)
{
    char part[96];
    snprintf(part, sizeof part, "\"t\":\"refused\",\"what\":\"%s\",\"why\":\"%s\"", what, why);
    int before = published();
    fake_mqtt_deliver(topic, payload);
    hp_check(published() == before + 1 && strstr(last(), part), "refused as %s %s (was: %s)", what, why, last());
    pass();
}

static void two_publishers(void)
{
    /* Before any document, and without making the panel think its server added it. */
    fake_mqtt_deliver_retained(TOPIC("state/cluster"), "{\"load\":3,\"temp\":41,\"nodes\":[{\"id\":\"a\"}]}");
    hp_advance_ms(5000);   /* until then the server's screen may be on its way (UI-210) */
    pass();
    holds("sys_title", "Waiting for approval", "a source is not the server's first message");
    send(TOPIC("doc"), PAGE);
    holds("cluster.load", "3", "a source sent before the document applies when it is built");

    int reads = (int) hp_view_reads(), patches = s_patches;
    send(TOPIC("state/weather_2"), "{\"temp\":9,\"sky\":\"clear\"}");
    holds("weather_2.temp", "9", "a second publisher adds its values");
    holds("cluster.temp", "41", "beside the first one's");
    send(TOPIC("state/cluster"), "{\"load\":7}");
    holds("cluster.load", "7", "a source's next message replaces its values");
    holds("cluster.temp", NULL, "a key it no longer names goes");
    holds("weather_2.sky", "clear", "and the other source's stay");
    hp_check((int) hp_view_reads() == reads && s_patches > patches, "a source is patched in, the document not read again");
}

static void the_plain_state(void)
{
    send(TOPIC("state"), "{\"n\":\"one\",\"cluster.load\":1}");
    holds("n", "one", "the plain state works as before");
    holds("cluster.load", "7", "a source wins over the state's key of the same name");
    holds("weather_2.temp", "9", "replacing the state keeps the sources");
    send(TOPIC("patch"), "{\"n\":\"two\"}");
    holds("n", "two", "a patch works as before");
    holds("cluster.load", "7", "and keeps the sources");
    send(TOPIC("state"), "{}");
    holds("n", NULL, "an empty state");
    holds("cluster.load", "7", "keeps the sources");
    send(TOPIC("doc"), NEXT);
    holds("cluster.load", "7", "a new document keeps them");
    holds("weather_2.sky", "clear", "all of them");
}

static void pieces(void)
{
    const char *text = "{\"load\":12,\"note\":\"seven bytes at a time\"}";
    size_t total = strlen(text);
    for (size_t off = 0; off < total; off += 7) {
        char piece[8] = { 0 };
        memcpy(piece, text + off, total - off < 7 ? total - off : 7);
        fake_mqtt_deliver_fragment(off ? NULL : TOPIC("state/cluster"), piece, (int) total, (int) off);
    }
    pass();
    holds("cluster.note", "seven bytes at a time", "a source in seven-byte pieces is taken");
}

static void bad_names(void)
{
    refused(TOPIC("state/g"), "{\"a\":1}", "state/g", "name");
    refused(TOPIC("state/Cluster"), "{\"a\":1}", "state/Cluster", "name");
    refused(TOPIC("state/2nd"), "{\"a\":1}", "state/2nd", "name");
    refused(TOPIC("state/_x"), "{\"a\":1}", "state/_x", "name");
    refused(TOPIC("state/a.b"), "{\"a\":1}", "state/a.b", "name");
    refused(TOPIC("state/abcdefghijklmnopq"), "{\"a\":1}", "state/abcdefghijklmnopq", "name");
    holds("g.a", NULL, "and nothing is held for them");
    send(TOPIC("state/abcdefghijklmnop"), "{\"a\":1}");
    holds("abcdefghijklmnop.a", "1", "sixteen bytes is a name");
    send(TOPIC("state/abcdefghijklmnop"), "");
    int before = published();
    send(TOPIC("state/abcdefghijklmnopqrstuvwxyz"), "{\"a\":1}");
    send(TOPIC("state/"), "{\"a\":1}");
    hp_eq_int(published(), before, "an empty name and one past the leaf are only logged");
}

static void bad_payloads(void)
{
    refused(TOPIC("state/cluster"), "[1,2]", "state/cluster", "parse");
    refused(TOPIC("state/cluster"), "{\"load\":1,}", "state/cluster", "parse");
    refused(TOPIC("state/cluster"), "7", "state/cluster", "parse");
    refused(TOPIC("state/cluster"), "{\"a\":1,\"a\":2}", "state/cluster", "duplicate_key");
    refused(TOPIC("state/cluster"), "{\"k23456789012345678901234567890123456789012345678901234567\":1}", "state/cluster",
            "too_large");
    static char big[2100];
    size_t head = (size_t) snprintf(big, sizeof big, "{\"pad\":\"");
    memset(big + head, 'p', 2048 - head - 2);
    memcpy(big + 2046, "\"}", 3);
    send(TOPIC("state/big"), big);
    hp_check(strlen(big) == 2048 && hp_state_str("big.pad"), "2,048 bytes are taken");
    send(TOPIC("state/big"), "");
    big[2046] = 'p';
    memcpy(big + 2047, "\"}", 3);
    refused(TOPIC("state/cluster"), big, "state/cluster", "too_large");
    holds("cluster.load", "12", "and the source keeps what it had");

    fake_heap_internal_free = PLUG_HEAP_RESERVE + 10;
    refused(TOPIC("state/cluster"), "{\"load\":99}", "state/cluster", "no_memory");
    fake_heap_internal_free = SIZE_MAX;
    pass();
    holds("cluster.load", "12", "so it does with no room");
}

static void removal_and_bounds(void)
{
    send(TOPIC("state/cluster"), "");
    holds("cluster.load", NULL, "an empty retained message removes the source");
    holds("weather_2.temp", "9", "and only it");
    int before = published();
    send(TOPIC("state/nobody"), "");
    hp_eq_int(published(), before, "removing a source that is not held says nothing");

    char topic[96];
    for (int source = 1; source < 8; source++) {   /* weather_2 holds one slot */
        snprintf(topic, sizeof topic, TOPIC("state/s%d"), source);
        send(topic, "{\"v\":1}");
    }
    holds("s7.v", "1", "eight sources are held");
    refused(TOPIC("state/ninth"), "{\"v\":1}", "state/ninth", "too_many");
    holds("ninth.v", NULL, "a ninth is not");
    send(TOPIC("state/s1"), "{\"v\":2}");
    holds("s1.v", "2", "and one of the eight still changes");
    send(TOPIC("state/s1"), "");
    send(TOPIC("state/ninth"), "{\"v\":3}");
    holds("ninth.v", "3", "a removal frees its place");
    for (int source = 2; source < 8; source++) {
        snprintf(topic, sizeof topic, TOPIC("state/s%d"), source);
        send(topic, "");
    }
    send(TOPIC("state/ninth"), "");
}

static void reconnect(void)
{
    send(TOPIC("state/cluster"), "{\"load\":5}");
    fake_mqtt_disconnect();
    pass();
    pass();
    pass();
    pass();
    holds("cluster.load", "5", "offline, the sources stay");
    fake_mqtt_connect();
    /* weather_2 was removed while the panel was away: the broker replays only the other. */
    fake_mqtt_deliver_retained(TOPIC("state/cluster"), "{\"load\":6}");
    pass();
    holds("cluster.load", "6", "the replay is taken");
    holds("weather_2.temp", "9", "and nothing goes while the replay may still be arriving");
    pass();
    pass();
    pass();
    holds("weather_2.temp", NULL, "a source the broker no longer holds goes");
    holds("cluster.load", "6", "the replayed one stays");
    pass();
    holds("cluster.load", "6", "for good");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_patch_hook = count_patch;
    hp_boot();
    pass();
    fake_mqtt_connect();
    handed_off();
    hp_check(fake_mqtt_subscribe_qos(TOPIC("state/+")) == 1, "dn/lumilang/state/+ is subscribed at QoS 1");
    hp_open("lumilang-remote");
    pass();

    two_publishers();
    the_plain_state();
    pieces();
    bad_names();
    bad_payloads();
    removal_and_bounds();
    reconnect();
    return hp_done("lumilang-remote named sources (plugin)");
}
