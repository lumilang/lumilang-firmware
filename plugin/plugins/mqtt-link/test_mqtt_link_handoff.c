/* @req PLG-93
 *
 * esp-mqtt's task holds its API lock through a network wait (10 s here). The UI task's publishes, health from the
 * presence watcher and a plugin's alike, return at once; the worker waits instead and enqueues them in order, QoS and
 * retain as given; what the hand-off cannot hold is refused and counted in up/health's mqtt_drop (display-fleet#2618).
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

static void (*s_watcher)(void);

void presence_watcher_set(void (*watcher)(void));
void presence_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

bool ctrl_health(char *out, size_t size);   // namecheck: ok the core's function this double replaces
bool ctrl_health(char *out, size_t size)    // namecheck: ok the core's function this double replaces
{
    return (size_t) snprintf(out, size, "{\"up_ms\":1}") < size;
}

static void topic(char *out, size_t size, const char *leaf)
{
    snprintf(out, size, "disp/%s/up/%s", cap_mqtt_id(), leaf);
}

/* The publish `back` before the newest is `payload` on `leaf`, at `qos`, retained or not. */
static void sent(int back, const char *leaf, const char *payload, const char *what)
{
    char want[96];
    const char *on = "";
    topic(want, sizeof want, leaf);
    const char *got = fake_mqtt_publish_back(back, &on);
    hp_check(got && !strcmp(got, payload) && !strcmp(on, want), "%s (was %s on %s)", what, got ? got : "(none)", on);
}

static void ui_never_waits(void)
{
    int before = fake_mqtt_publish_count();
    fake_mqtt_hold_lock_ms(10000);
    int64_t start = hp_now_ms();
    hp_check(cap_mqtt_publish("lumilang/emit", "first", 5, 0, false), "a touch's emit is taken while the lock is held");
    hp_check(cap_mqtt_publish("lumilang/report", "kept", 4, 1, true), "a retained report behind it");
    hp_check(cap_mqtt_publish("lumilang/emit", "second", 6, 0, false), "and a second emit");
    s_watcher();   /* the display went off: health now */
    hp_tick();
    hp_eq_int((int) (hp_now_ms() - start), 33, "the UI pass that made them took one refresh period, not the lock's 10 s");
    hp_eq_int((int) fake_mqtt_lock_waited_ms(), 0, "the UI task never waited on esp-mqtt's lock");
    hp_eq_int(fake_mqtt_publish_count(), before, "and nothing was enqueued on it");

    hp_settle(100);
    hp_check(fake_mqtt_lock_waited_ms() >= 9900, "the worker waited the lock out instead (%ld ms)", fake_mqtt_lock_waited_ms());
    hp_eq_int(fake_mqtt_publish_count(), before + 4, "then all four went out");
    sent(3, "lumilang/emit", "first", "in the order they were made: the first emit");
    sent(2, "lumilang/report", "kept", "the report");
    int qos = -1, retain = -1;
    char report[96];
    topic(report, sizeof report, "lumilang/report");
    fake_mqtt_published(report, &qos, &retain);
    hp_check(qos == 1 && retain == 1, "at the QoS and retain it was given (qos %d retain %d)", qos, retain);
    sent(1, "lumilang/emit", "second", "the second emit after it");
    sent(0, "health", "{\"up_ms\":1,\"mqtt_drop\":0}", "and the watcher's health last, nothing dropped");
    char health[96];
    topic(health, sizeof health, "health");
    fake_mqtt_published(health, &qos, &retain);
    hp_check(qos == 0 && retain == 1, "health QoS 0 and retained, as before (qos %d retain %d)", qos, retain);
}

static void full_is_counted(void)
{
    static char big[4096];
    memset(big, 'x', sizeof big - 1);
    fake_mqtt_hold_lock_ms(10000);
    int taken = 0, refused = 0;
    for (int message = 0; message < 20; message++) {
        if (cap_mqtt_publish("lumilang/report", big, sizeof big - 1, 0, true)) {
            taken++;
        } else {
            refused++;
        }
    }
    hp_check(taken >= 15 && refused >= 1, "past 64 KB waiting, a publish is refused (%d taken, %d refused)", taken, refused);
    handed_off();
    hp_advance_ms(60000);
    handed_off();
    char want[64], health[96];
    snprintf(want, sizeof want, "{\"up_ms\":1,\"mqtt_drop\":%d}", refused);
    topic(health, sizeof health, "health");
    const char *said = fake_mqtt_published(health, NULL, NULL);
    hp_check(said && !strcmp(said, want), "and every refusal is counted in the next health (was %s)", said ? said : "(none)");
}

int main(void)
{
    connect_link();
    handed_off();   /* the link's own first pass */
    hp_check(s_watcher != NULL, "mqtt-link watches the display's presence");
    ui_never_waits();
    full_is_counted();
    return hp_done("mqtt-link hands the UI task's publishes off (plugin)");
}
