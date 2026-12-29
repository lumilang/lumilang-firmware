/* @req DEV-13
 *
 * A paired panel redials a server that did not answer every second for 30 s, then 3, 5, 10 and 20 s, with +-25 %
 * spread; a refused login is asked again only after 20 s (SEC-36: five refused CONNECTs in a minute shut it out).
 */
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"

/* Ticks until the next reconnect call, at most `cap` ms; the elapsed ms, or -1. */
static int until_redial(int cap)
{
    int calls = fake_mqtt_reconnect_calls();
    int64_t start = hp_now_ms();
    while (hp_now_ms() - start < cap) {
        hp_advance_ms(50);
        hp_tick();
        if (fake_mqtt_reconnect_calls() != calls) {
            return (int) (hp_now_ms() - start);
        }
    }
    return -1;
}

/* One failed dial; the wait before the next lies in [lo, hi] (the spread and the 50 ms tick included). */
static void fails_then(int lo, int hi, const char *what)
{
    fake_mqtt_transport_error();
    int waited = until_redial(hi + 1000);
    hp_check(waited >= lo && waited <= hi + 150, "%s: waited %d ms, wanted %d to %d", what, waited, lo, hi);
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "ws://192.168.1.40:8123/api/lumilang/mqtt");
    fake_keep_seed("mqtt-link", "id", "dfp_0123456789abcdef");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    hp_boot();
    hp_advance_ms(1000);
    hp_tick();
    hp_eq_int(fake_mqtt_live_clients(), 1, "a client is dialing the paired server");
    hp_check(!fake_mqtt_last_auto_reconnect(), "the panel paces its own redials on a WebSocket");
    hp_eq_int(fake_mqtt_last_reconnect_ms(), 20000, "esp-mqtt's own wait stays at 20 s");
    hp_eq_int(fake_mqtt_last_timeout_ms(), 4000, "one dial gives up after 4 s, not esp-mqtt's 10 s");

    /* A server that does not answer: 1 s for the first 30 s since the first failure ... */
    int64_t first = hp_now_ms();
    int slept = 0;
    while (hp_now_ms() - first < 29000) {
        fails_then(750, 1250, "the first 30 s: every second");
        slept++;
    }
    hp_check(slept >= 20, "at least 20 dials in the first 30 s (%d)", slept);
    /* ... then 3 s up to 2 minutes, 5 s up to 3, 10 s up to 5, and 20 s after. */
    while (hp_now_ms() - first < 31000) {
        fails_then(750, 3750, "across the 30 s edge");
    }
    while (hp_now_ms() - first < 118000) {
        fails_then(2250, 3750, "30 s to 2 minutes: about every 3 s");
    }
    while (hp_now_ms() - first < 122000) {
        fails_then(2250, 6250, "across the 2 minute edge");
    }
    while (hp_now_ms() - first < 175000) {
        fails_then(3750, 6250, "2 to 3 minutes: about every 5 s");
    }
    while (hp_now_ms() - first < 185000) {
        fails_then(3750, 12500, "across the 3 minute edge");
    }
    while (hp_now_ms() - first < 290000) {
        fails_then(7500, 12500, "3 to 5 minutes: about every 10 s");
    }
    while (hp_now_ms() - first < 310000) {
        fails_then(7500, 25000, "across the 5 minute edge");
    }
    fails_then(15000, 25000, "after 5 minutes: every 20 s");
    fails_then(15000, 25000, "and stays there for a server that is really away");

    /* esp-mqtt still busy with the last dial refuses the call: asked again a second later, not dropped. */
    fake_mqtt_transport_error();
    fake_mqtt_reconnect_refuse(1);
    int calls = fake_mqtt_reconnect_calls();
    int waited = until_redial(30000);
    hp_check(waited > 15000 && waited < 27000, "a reconnect esp-mqtt did not take is not counted (%d)", waited);
    hp_check(fake_mqtt_reconnect_calls() == calls + 1, "and is asked again a second later");

    fake_mqtt_refuse(5);                   /* not authorized: the panel was removed there */
    waited = until_redial(30000);
    hp_check(waited >= 20000 && waited <= 25100, "a refused login is asked again after 20 s, not sooner (%d)", waited);
    fake_mqtt_refuse(5);
    waited = until_redial(30000);
    hp_check(waited >= 20000 && waited <= 25100, "and again 20 s, however long the panel has been trying (%d)", waited);

    fake_mqtt_connect();
    fake_mqtt_subscribed();
    fake_mqtt_disconnect();                /* an established session lost: the count starts anew */
    waited = until_redial(30000);
    hp_check(waited >= 750 && waited <= 1300, "a server that was there is looked for again within a second (%d)", waited);

    return hp_done("mqtt-link redials a paired server fast, then backs off (plugin)");
}
