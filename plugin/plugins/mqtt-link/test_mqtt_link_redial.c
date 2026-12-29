/* @req WEB-16 @req SEC-36 @req PROV-2
 *
 * A dial that failed without reaching the server is tried again 1, 2 and 4 s later, not after esp-mqtt's 20 s wait:
 * a paired panel that waited out 20 s after its first dial showed "connecting" for half a minute. A server that
 * refused the login keeps the 20 s: a paired server shuts an address out for ten minutes after five refused logins in
 * a minute, and only a login that reached it counts.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdbool.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

static void run_ms(int ms)
{
    for (int done = 0; done < ms; done += 33) {   /* a tick is one 33 ms refresh; the UI task wakes every 20 ms */
        hp_tick();
    }
}

static void redials_after(int ms, int total, const char *what)
{
    int before = total - 1;
    run_ms(ms - 200);
    hp_eq_int(fake_mqtt_reconnect_calls(), before, what);   /* not yet */
    run_ms(200 + 100);
    hp_eq_int(fake_mqtt_reconnect_calls(), total, what);
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "ws://192.168.1.20:8123/api/lumilang/mqtt");
    fake_keep_seed("mqtt-link", "id", "dfp_0123456789abcdef");
    fake_keep_seed_secret("mqtt-link", "pass", "pw");
    hp_check(hp_boot() == 0, "mqtt-link starts on a paired server");
    run_ms(1500);
    hp_eq_int(fake_mqtt_live_clients(), 1, "the first dial is made");
    hp_eq_int(fake_mqtt_last_reconnect_ms(), 20000, "esp-mqtt's own wait stays 20 s");

    fake_mqtt_transport_error();
    redials_after(1000, 1, "a dial that failed is tried again 1 s later");
    fake_mqtt_transport_error();
    redials_after(2000, 2, "the next one 2 s later");
    fake_mqtt_transport_error();
    redials_after(4000, 3, "and the next one 4 s later");
    fake_mqtt_transport_error();
    run_ms(10000);
    hp_eq_int(fake_mqtt_reconnect_calls(), 3, "after that esp-mqtt's 20 s wait stands");

    fake_mqtt_connect();
    fake_mqtt_subscribed();
    fake_mqtt_disconnect();
    redials_after(1000, 4, "a link that was up and dropped starts the quick tries again");
    fake_mqtt_refuse(5);
    run_ms(30000);
    hp_eq_int(fake_mqtt_reconnect_calls(), 4, "a refused login is never asked again early");
    return hp_done("mqtt-link tries a failed dial again at once (plugin)");
}
