/* @req PLG-151
 *
 * The plain state and the named sources are held to one state's size together: the renderer is never handed more, and
 * no publisher stops another's updates.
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

#define STATE_LIMIT 32768u   /* lumilang.c refuses a larger tree whole (SEC-22) */
#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{n}\"}}"
#define REPORT_TOPIC "disp/" FAKE_IDENT_ID "/up/lumilang/report"

extern void (*hp_patch_hook)(const plug_entry_t *app, const char *state_json);   // namecheck: ok the harness's name

static char s_given[128 * 1024];   /* the last state handed to the renderer */
static size_t s_given_length, s_largest_bytes;
static int s_publish_mark;

static bool keep(void *context, const char *piece, size_t length)
{
    (void) context;
    if (s_given_length + length >= sizeof s_given) return false;
    memcpy(s_given + s_given_length, piece, length);
    s_given_length += length;
    s_given[s_given_length] = '\0';
    return true;
}

static void rendered(const plug_entry_t *app, const char *state_json)
{
    (void) app;
    if (state_json != plug_state_doc || !plug_state_peek()) return;
    s_given_length = 0;
    plug_doc_json(plug_state_peek(), keep, NULL);
    size_t bytes = hp_tree_bytes(s_given);
    if (bytes > s_largest_bytes) s_largest_bytes = bytes;
}

static void send(const char *topic, const char *payload)
{
    handed_off();
    s_publish_mark = fake_mqtt_publish_count();
    fake_mqtt_deliver(topic, payload);
    pass();
}

/* How many refusals of `what` for `why` the last send() caused. */
static int refusals(const char *what, const char *why)
{
    char part[96];
    snprintf(part, sizeof part, "\"t\":\"refused\",\"what\":\"%s\",\"why\":\"%s\"", what, why);
    int found = 0;
    for (int back = 0; back < fake_mqtt_publish_count() - s_publish_mark; back++) {
        const char *topic = NULL;
        const char *payload = fake_mqtt_publish_back(back, &topic);
        if (payload && !strcmp(topic, REPORT_TOPIC) && strstr(payload, part)) found++;
    }
    return found;
}

static bool shows(const char *text) { return strstr(s_given, text) != NULL; }

static void within(const char *when)
{
    hp_check(s_largest_bytes <= STATE_LIMIT, "%s: the renderer is never handed more than %u B (largest %zu)", when,
             STATE_LIMIT, s_largest_bytes);
    s_largest_bytes = 0;
}

/* `{"series":[first,7,7,...]}` with `count` numbers; 1,016 make 2,044 bytes. */
static const char *series(int count, int first)
{
    static char text[40000];
    size_t at = (size_t) snprintf(text, sizeof text, "{\"series\":[%d", first);
    for (int number = 1; number < count; number++) {
        text[at++] = ',';
        text[at++] = '7';
    }
    memcpy(text + at, "]}", 3);
    return text;
}

#define SOURCE_NUMBERS 1016

static void eight_full_sources(void)
{
    char topic[] = TOPIC("state/a");
    size_t letter = sizeof topic - 2;
    const char *names = "abcdefhi";   /* `g` is the globals' */
    hp_eq_int((int) strlen(series(SOURCE_NUMBERS, 1)), 2044, "a source of 2,044 bytes");
    for (int source = 0; source < 8; source++) {
        topic[letter] = names[source];
        send(topic, series(SOURCE_NUMBERS, 1));
    }
    within("eight sources of 2,044 B");
    hp_check(shows("\"a.series\"") && shows("\"h.series\""), "seven are shown");
    hp_check(!shows("\"i.series\""), "the eighth, which does not fit, is not");
    hp_eq_int(refusals("state/i", "too_large"), 1, "and is reported refused");
    send(TOPIC("patch"), "{\"n\":\"after\"}");
    hp_check(shows("\"n\":\"after\"") && shows("\"h.series\""), "a patch still applies");
    send(TOPIC("state/a"), series(SOURCE_NUMBERS, 2));
    hp_check(shows("\"a.series\":[2,"), "and a source still changes");
    send(TOPIC("state/i"), "{\"load\":1}");
    hp_check(shows("\"i.load\":1"), "the eighth's smaller message is taken");
    send(TOPIC("state/i"), series(SOURCE_NUMBERS, 1));
    hp_eq_int(refusals("state/i", "too_large"), 1, "its larger one is refused");
    hp_check(shows("\"i.load\":1"), "and it keeps what it had");
    within("after the refusals");
    for (int source = 0; source < 8; source++) {
        topic[letter] = names[source];
        send(topic, "");
    }
}

static void large_plain_state_then_a_source(void)
{
    hp_eq_int((int) hp_tree_bytes(series(7250, 1)), 29312, "a plain state of 29,312 B");
    send(TOPIC("state"), series(7250, 1));
    hp_check(shows("\"series\":[1,"), "is shown");
    send(TOPIC("state/cluster"), series(SOURCE_NUMBERS, 1));
    within("a 29,312 B state and a source");
    hp_eq_int(refusals("state/cluster", "too_large"), 1, "the source that does not fit beside it is refused");
    hp_check(!shows("\"cluster.series\""), "and not shown");
    send(TOPIC("patch"), "{\"n\":\"still\"}");
    hp_check(shows("\"n\":\"still\""), "a patch still applies");
    send(TOPIC("state/cluster"), "{\"load\":1}");
    hp_check(shows("\"cluster.load\":1"), "a smaller message of that source is taken");
    send(TOPIC("state/cluster"), series(SOURCE_NUMBERS, 1));
    hp_check(shows("\"cluster.load\":1"), "which it keeps when the next does not fit");
    send(TOPIC("state/cluster"), "");
}

static void a_plain_state_that_grows(void)
{
    send(TOPIC("state"), "{\"n\":\"small\"}");
    send(TOPIC("state/x"), series(SOURCE_NUMBERS, 3));
    send(TOPIC("state/y"), series(SOURCE_NUMBERS, 4));
    hp_check(shows("\"x.series\"") && shows("\"y.series\""), "two sources beside a small state");
    send(TOPIC("state"), series(6500, 1));   /* room for one of them */
    within("a state grown past its sources");
    hp_check(shows("\"series\":[1,"), "the plain state is shown");
    hp_check(shows("\"x.series\":[3,") && !shows("\"y.series\""), "with the source that still fits");
    hp_eq_int(refusals("state/y", "left_out"), 1, "the other is reported left out");
    send(TOPIC("patch"), "{\"n\":\"next\"}");
    hp_check(shows("\"n\":\"next\""), "a patch applies");
    hp_eq_int(refusals("state/y", "left_out"), 0, "and the report is not repeated");
    send(TOPIC("state/x"), series(SOURCE_NUMBERS, 5));
    hp_check(shows("\"x.series\":[5,") && !shows("\"y.series\""), "the shown source's update is not displaced");
    send(TOPIC("state/y"), series(SOURCE_NUMBERS, 6));
    hp_eq_int(refusals("state/y", "too_large"), 1, "the left-out one's new message is refused");
    send(TOPIC("state/z"), "{\"load\":2}");
    hp_check(shows("\"z.load\":2") && shows("\"x.series\":[5,"), "a third publisher's small source is shown");
    send(TOPIC("state"), "{\"n\":\"small\"}");
    hp_check(shows("\"y.series\":[4,") && shows("\"x.series\":[5,"), "it is back, with what it last had, once it fits");
    within("after it shrank");
    send(TOPIC("state/x"), "");
    send(TOPIC("state/y"), "");
    send(TOPIC("state/z"), "");
}

static void a_plain_state_over_the_limit(void)
{
    send(TOPIC("state/z"), "{\"load\":3}");
    send(TOPIC("state"), series(8200, 9));
    within("a state over the limit by itself");
    hp_eq_int(refusals("state", "too_large"), 1, "it is reported refused");
    hp_check(shows("\"n\":\"small\"") && !shows("\"series\""), "and the last one that fit stays");
    send(TOPIC("state/z"), "{\"load\":4}");
    hp_check(shows("\"z.load\":4"), "sources still change");
    send(TOPIC("state"), series(7250, 1));
    send(TOPIC("patch"), series(8200, 9));
    hp_eq_int(refusals("patch", "too_large"), 1, "a patch past the limit is refused");
    hp_check(shows("\"series\":[1,"), "and changes nothing");
    send(TOPIC("patch"), "{\"n\":\"on\"}");
    hp_check(shows("\"n\":\"on\""), "the next applies");
    send(TOPIC("state/z"), "");

    hp_eq_int((int) hp_tree_bytes(series(8125, 8)), (int) STATE_LIMIT, "a state exactly at the limit");
    send(TOPIC("state"), series(8125, 8));
    hp_check(shows("\"series\":[8,"), "is shown, without sys_link, which would take it past");
    within("a state at the limit");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_patch_hook = rendered;
    hp_boot();
    pass();
    fake_mqtt_connect();
    handed_off();
    hp_open("lumilang-remote");
    pass();
    send(TOPIC("doc"), PAGE);
    send(TOPIC("state"), "{}");

    eight_full_sources();
    large_plain_state_then_a_source();
    a_plain_state_that_grows();
    a_plain_state_over_the_limit();
    return hp_done("lumilang-remote named sources, one state's size (plugin)");
}
