/* @req PLG-94
 *
 * A new document from the server (or the first retained one of a boot) brings the Remote screen to the front only
 * when the panel is home or its person has been away; it never displaces an
 * app in use, and says so. Needs a home app and a second app:
 *
 *     python3 plugin/host/harness.py test lumilang-remote --with launcher --with calculator
 */
#include <stdio.h>
#include <string.h>

#include "plug.h"
#include "fakes.h"
#include "hostplug.h"

#define DOC(id) "{\"lumilang\":1,\"id\":\"" id "\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"
#define REPORT "disp/" FAKE_IDENT_ID "/up/lumilang/report"

/* `payload` to dn/lumilang/`leaf`, live or as the broker's retained replay, a
 * pass later: `front` is the app in front, or the check `what` fails. */
static void sent(bool replay, const char *leaf, const char *payload, const char *front, const char *what)
{
    char topic[64];
    snprintf(topic, sizeof topic, "disp/" FAKE_IDENT_ID "/dn/lumilang/%s", leaf);
    if (replay) fake_mqtt_deliver_retained(topic, payload);
    else fake_mqtt_deliver(topic, payload);
    hp_advance_ms(1000);
    hp_tick();
    hp_check(hp_active_id() && !strcmp(hp_active_id(), front), "%s (in front: %s)", what,
             hp_active_id() ? hp_active_id() : "nothing");
}

/* The retained report says `part`. */
static void reported(const char *part, const char *what)
{
    for (int round = 0; round < 2; round++) {   /* mqtt-link's hand-off reaches the client on a later pass (PLG-93) */
        hp_tick();
        hp_settle(100);
    }
    const char *r = fake_mqtt_published_retained(REPORT);
    hp_check(r && strstr(r, part), "%s (was: %s)", what, r ? r : "(none)");
}

static void to(const char *app, uint32_t quiet_ms)
{
    hp_open(app);
    hp_set_quiet_ms(quiet_ms);
    sent(false, "state", "{}", app, "an app opened by hand is in front");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();   /* a panel past its first boot: mqtt-link names it by its ident id */
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    if (!plug_find("launcher") || !plug_find("calculator")) {
        hp_skip("the set has no launcher and second app: run with --with launcher --with calculator");
        return hp_done("lumilang-remote front (plugin)");
    }
    hp_advance_ms(1000);
    hp_tick();                                /* mqtt-link starts its client */
    fake_mqtt_connect();
    to("launcher", UINT32_MAX);

    sent(true, "doc", DOC("one"), "lumilang-remote", "the first retained document of a boot takes the front");
    to("launcher", UINT32_MAX);
    sent(false, "doc", DOC("one"), "launcher", "the same bytes published again do not");
    sent(false, "doc", DOC("two"), "lumilang-remote", "a new document published live takes it");
    hp_eq_str(hp_doc(), DOC("two"), "and it is the one built");
    hp_advance_ms(1000);
    hp_tick();
    reported("\"t\":\"built\",\"id\":\"two\"", "and reported built");

    to("launcher", UINT32_MAX);
    sent(false, "patch", "{\"n\":1}", "launcher", "a patch does not take the front");
    sent(false, "state", "{\"n\":2}", "launcher", "nor does a state");
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    sent(true, "doc", DOC("two"), "launcher", "a reconnect replay of the document does not");
    sent(true, "state", "{\"n\":3}", "launcher", "nor of the state");

    to("calculator", 5000);
    sent(false, "doc", DOC("three"), "calculator", "a document 5 s after a touch does not take the front");
    reported("\"id\":\"three\",\"shown\":false,\"why\":\"app calculator in use\"", "and the report says why");
    sent(false, "state", "{}", "calculator", "and it is not retried on later passes");
    to("calculator", 0);
    sent(false, "doc", DOC("four"), "calculator", "a sheet or modal up never gives the front");
    to("calculator", PLUG_FRONT_QUIET_MS - 1);
    sent(false, "doc", DOC("five"), "calculator", "one ms short of the quiet time still holds");
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    to("calculator", PLUG_FRONT_QUIET_MS * 10);
    sent(true, "doc", DOC("five"), "calculator", "a replay does not take the front from an idle app either");

    sent(false, "doc", DOC("six"), "lumilang-remote", "a document while the panel was idle takes the front");
    hp_eq_str(hp_doc(), DOC("six"), "and it is the one built");

    to("launcher", UINT32_MAX);
    hp_refuse_next_render();
    sent(false, "doc", DOC("bad"), "lumilang-remote", "a document the renderer refuses takes the front as any other");
    reported("\"t\":\"refused\",\"what\":\"doc\",\"why\":\"render\"", "and is reported refused, not built");
    hp_eq_str(hp_state_str("sys_title"), "This screen could not be shown", "and the panel's own screen says so");
    hp_refuse_next_render();
    sent(false, "doc", DOC("worse"), "lumilang-remote", "a second one is refused over that screen");
    reported("\"t\":\"refused\",\"what\":\"doc\",\"why\":\"render\"", "and reported");
    for (int round = 0; round < 5; round++) {
        hp_advance_ms(1000);
        hp_tick();
    }
    hp_eq_str(hp_state_str("sys_title"), "This screen could not be shown", "and the words stay");
    sent(false, "doc", DOC("good"), "lumilang-remote", "the next one is drawn");
    reported("\"t\":\"built\",\"id\":\"good\"", "and reported built");
    hp_eq_str(hp_doc(), DOC("good"), "and is on the glass");

    to("calculator", 1000);
    sent(false, "doc", DOC("seven"), "calculator", "held again");
    hp_open("lumilang-remote");
    hp_tick();
    hp_eq_str(hp_doc(), DOC("seven"), "opened by hand, Remote screen shows the held document");
    return hp_done("lumilang-remote front (plugin)");
}
