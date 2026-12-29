/* @req WEB-16 @req SEC-36
 *
 * A panel paired with its server over the WebSocket dials it again at once when the first dial got no answer (the
 * server was busy, or still starting), then more slowly, and never faster than every 20 s after the server refused its
 * login: a removed panel asks too seldom to be shut out (SEC-36), a panel that only arrived early is not left waiting
 * 20 s for a server that is back in two.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"

/* Until the panel's own clock is `ms` further on; a tick may take time of its own. */
static void wait_ms(int ms)
{
    int64_t end = hp_now_ms() + ms;
    while (hp_now_ms() < end) {
        hp_advance_ms(50);
        hp_tick();
    }
}

/* The dial after a failure comes after `delay` and not before. */
static void redial_after(int delay, const char *what)
{
    int calls = fake_mqtt_reconnect_calls();
    int64_t armed = hp_now_ms();
    wait_ms(delay - 300);
    hp_check(fake_mqtt_reconnect_calls() == calls, "not before %d ms: %s", delay, what);
    wait_ms(delay - (int) (hp_now_ms() - armed) + 200);
    hp_check(fake_mqtt_reconnect_calls() == calls + 1, "by %d ms: %s", delay, what);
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
    int64_t t0 = hp_now_ms();             /* at or after the first dial */
    wait_ms(1000);
    hp_eq_int(fake_mqtt_live_clients(), 1, "a client is dialing the paired server");
    hp_check(!fake_mqtt_last_auto_reconnect(), "the panel paces its own redials on a WebSocket");
    hp_eq_int(fake_mqtt_last_reconnect_ms(), 20000, "a removed panel still asks only every 20 s");

    fake_mqtt_transport_error();           /* the server took the connection and never answered */
    redial_after(1000, "a first dial with no answer is tried again at once");
    fake_mqtt_transport_error();
    redial_after(4000, "then after 4 s");
    fake_mqtt_transport_error();
    redial_after(10000, "then after 10 s");
    /* Four dials have begun (the first and three redials): the fifth waits until the first is a minute old, however the
     * dials ended, so the server never counts five silent logins in a minute (SEC-36). */
    fake_mqtt_transport_error();
    int calls = fake_mqtt_reconnect_calls();
    wait_ms((int) (t0 + 55000 - hp_now_ms()));
    hp_check(fake_mqtt_reconnect_calls() == calls, "the fifth start inside a minute is held back");
    wait_ms((int) (t0 + 62500 - hp_now_ms()));
    hp_check(fake_mqtt_reconnect_calls() == calls + 1, "and made once the first dial is a minute old");
    fake_mqtt_transport_error();
    redial_after(20000, "then every 20 s");
    fake_mqtt_transport_error();
    redial_after(20000, "and stays there for a server that is really away");

    fake_mqtt_transport_error();           /* esp-mqtt still busy with the last dial and refuses the call */
    fake_mqtt_reconnect_refuse(1);
    int before = fake_mqtt_reconnect_calls();
    wait_ms(20000 + 400);
    hp_check(fake_mqtt_reconnect_calls() == before, "a reconnect esp-mqtt did not take is not counted");
    wait_ms(1200);
    hp_check(fake_mqtt_reconnect_calls() == before + 1, "and is asked again a second later");

    fake_mqtt_refuse(5);                   /* not authorized: the panel was removed there */
    redial_after(20000, "a refused login is asked again after 20 s, not sooner");

    fake_mqtt_connect();
    fake_mqtt_subscribed();
    fake_mqtt_disconnect();                /* an established session lost: the count starts anew */
    redial_after(1000, "a server that was there is looked for again at once");

    return hp_done("mqtt-link redials a paired server at once, then backs off (plugin)");
}
