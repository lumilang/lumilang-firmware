/* @req LAB-13
 *
 * A reply of 30, 100 or 1000 lines crosses the broker whole, or its answer counts the lines lost (display-fleet#3342),
 * against fake_esp_mqtt.c's model of esp-mqtt v1.1.0's outbox: one queued message a loop pass, a pass ended by a
 * packet in or a one-second poll, and anything 30 s old deleted unsaid. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "esp_timer.h"
#include "test_mqtt_link_boot.h"

#define DN "disp/" FAKE_IDENT_ID "/dn/ctrl"
#define UP "disp/" FAKE_IDENT_ID "/up/ctrl"
#define ROUND_TRIP_MS 40   /* 1000 lines a round trip apart outlast esp-mqtt's 30 s expiry */
#define HEARD_MAX 2100

static char *s_heard[HEARD_MAX];
static int   s_heard_count;
static FILE *s_sink;   /* the transport's sink, kept for an answer given on another task */

static void wire(const char *topic, const char *payload)
{
    if (!strcmp(topic, UP) && s_heard_count < HEARD_MAX) {
        s_heard[s_heard_count++] = strdup(payload);
    }
}

static void forget(void)
{
    while (s_heard_count) {
        free(s_heard[--s_heard_count]);
    }
}

static void answer(int lines, int width, int seconds)
{
    static const char padding[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
    for (int line_number = 1; line_number <= lines; line_number++) {
        printf("@@BURST %04d/%04d %.*s\n", line_number, lines, width, padding);
        host_clock_advance_us((int64_t) seconds * 1000000 / lines);
    }
    fflush(stdout);
}

/* `BURST <lines> <width> [seconds]`: answered on this task, inside esp-mqtt's event handler, as DISCOVER is. */
void sim_control_feed(const char *line);   // namecheck: ok cap_control.c's weak hook names it
void sim_control_feed(const char *line)    // namecheck: ok cap_control.c's weak hook names it
{
    int lines = 0, width = 0, seconds = 0;
    s_sink = cap_control_sink();
    if (sscanf(line, "BURST %d %d %d", &lines, &width, &seconds) >= 2) {
        answer(lines, width, seconds);
    }
}

typedef struct {
    int      arrived;
    unsigned reported;
    bool     in_order;
} tally_t;

static tally_t count(void)
{
    tally_t tally = {.in_order = true};
    int next = 1;
    for (int heard_index = 0; heard_index < s_heard_count; heard_index++) {
        int number = 0, of = 0;
        unsigned lost = 0;
        if (sscanf(s_heard[heard_index], "@@BURST %d/%d", &number, &of) == 2) {
            tally.in_order &= number >= next;
            next = number + 1;
            tally.arrived++;
        } else if (sscanf(s_heard[heard_index], "@@ERR %u reply lines lost", &lost) == 1) {
            tally.reported += lost;
        }
    }
    return tally;
}

/* The client's loop, the plugin's tick and the worker for up to `seconds`, until every line is accounted for. */
static int run_until_told(int lines, int seconds)
{
    int waited = 0;
    for (tally_t tally = count(); waited < seconds && tally.arrived + (int) tally.reported < lines; tally = count()) {
        fake_mqtt_run_ms(1000);
        hp_tick();
        hp_settle(100);   /* the worker enqueues what the tick handed off */
        waited++;
    }
    fake_mqtt_run_ms(1000);   /* the last PUBACKs land, or a verb run next in the handler outlasts them */
    return waited;
}

static void judge(int lines, bool whole, const char *how)
{
    tally_t tally = count();
    hp_check(tally.in_order, "%s: the %d lines that came, came in order", how, tally.arrived);
    hp_check(tally.arrived + (int) tally.reported == lines, "%s: %d of %d lines arrived and %u were said lost",
             how, tally.arrived, lines, tally.reported);
    if (whole) {
        hp_eq_int(tally.arrived, lines, "and every one arrived");
    } else {
        hp_check(tally.reported > 0, "%s: the loss is said, with its count", how);
    }
    forget();
}

static void answered_on_the_mqtt_task(int lines)
{
    char command[32];
    snprintf(command, sizeof(command), "BURST %d 40", lines);
    int expired = fake_mqtt_expired();
    fake_mqtt_deliver(DN, command);
    int seconds = run_until_told(lines, 600);
    char how[64];
    snprintf(how, sizeof(how), "%d lines answered in the handler", lines);
    judge(lines, true, how);
    hp_eq_int(fake_mqtt_expired(), expired, "esp-mqtt's outbox deleted none of them");
    fprintf(stderr, "  %d lines over a %d ms round trip: %d s on the model's clock\n", lines, ROUND_TRIP_MS, seconds);
}

static void answered_on_another_task(void)
{
    hp_check(s_sink && cap_control_replies_borrow(s_sink), "a deferred verb borrows the transport's sink");
    answer(1000, 40, 0);
    cap_control_replies_give_back();
    run_until_told(1000, 600);
    judge(1000, true, "1000 lines from a borrowing task");
}

/* DISCOVER of a /27 in QEMU: 36 lines over 35 s of scanning, all inside the handler, so esp-mqtt's loop is stopped. */
static void answered_slowly_in_the_handler(void)
{
    fake_mqtt_deliver(DN, "BURST 36 40 35");
    run_until_told(36, 600);
    judge(36, true, "36 lines over 35 s in the handler");
}

static void more_than_the_queue_holds(void)
{
    fake_mqtt_deliver(DN, "BURST 1000 120");
    run_until_told(1000, 600);
    judge(1000, false, "1000 lines of 138 bytes, over cap_control's 64 KB queue");
}

static void a_broker_that_stops_answering(void)
{
    fake_mqtt_link_drops(true);   /* the window's four sent and never acknowledged: esp-mqtt deletes them at 30 s */
    fake_mqtt_deliver(DN, "BURST 30 40");
    fake_mqtt_run_ms(5000);
    fake_mqtt_link_drops(false);
    run_until_told(30, 600);
    judge(30, false, "30 lines while the broker stalls");
}

/* The PUBACK beats the worker's own record of the message id, as when esp-mqtt's task runs between the two. */
static void an_acknowledgement_before_its_record(void)
{
    fake_mqtt_acknowledge_at_once(true);
    hp_check(cap_control_replies_borrow(s_sink), "a deferred verb borrows the transport's sink again");
    answer(10, 40, 0);
    cap_control_replies_give_back();
    run_until_told(10, 600);
    fake_mqtt_acknowledge_at_once(false);
    run_until_told(10 + 1, 70);   /* past MQTT_LINK_REPLY_LOST_SECONDS: no false report */
    judge(10, true, "10 lines, each acknowledged before it was recorded");
}

/* Another publisher filled the hand-off's 64 KB: the replies it refuses are counted and said. */
static void a_full_hand_off(void)
{
    static char big[4096];
    memset(big, 'x', sizeof(big) - 1);
    hp_check(cap_control_replies_borrow(s_sink), "a deferred verb borrows the transport's sink once more");
    answer(3, 40, 0);
    for (size_t size = sizeof(big) - 1; size; size /= 8) {   /* to the last few bytes, too few for a reply */
        while (cap_mqtt_publish("lumilang/report", big, size, 0, false)) {
        }
    }
    cap_control_replies_give_back();
    run_until_told(3, 600);
    judge(3, false, "3 lines behind a full hand-off");
}

int main(void)
{
    connect_link();
    hp_advance_ms(10);   /* the connect's own QoS 1 messages acknowledged */
    fake_mqtt_on_wire(wire);
    fake_mqtt_outbox_model(ROUND_TRIP_MS);
    answered_on_the_mqtt_task(30);
    answered_on_the_mqtt_task(100);
    answered_on_the_mqtt_task(1000);
    answered_on_another_task();
    answered_slowly_in_the_handler();
    more_than_the_queue_holds();
    a_broker_that_stops_answering();
    an_acknowledgement_before_its_record();
    a_full_hand_off();
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "mqtt-link stops");
    return hp_done("mqtt-link carries a long reply whole or says what it lost (plugin)");
}
