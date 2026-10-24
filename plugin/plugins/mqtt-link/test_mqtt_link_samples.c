/* @req DEV-12
 *
 * The health, input and env samples go out once per health interval, not once per tick: while the clock is unset the
 * identity job answers every pass and each answer ticks mqtt-link at once. Seen in QEMU, 2026-10-13: 60 retained
 * health samples a second for the first seconds of a boot, the first of them the publish that went out malformed
 * (research/square-screen-faults-2026-10).
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

bool ctrl_health(char *out, size_t n);
bool ctrl_health(char *out, size_t n)
{
    return (size_t) snprintf(out, n, "{\"up_ms\":1}") < n;
}

int main(void)
{
    provision_plaintext_broker();

    hp_check(hp_boot() == 0, "mqtt-link starts");
    for (int i = 0; i < 3 && !fake_mqtt_live_clients(); i++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
    hp_eq_int(fake_mqtt_live_clients(), 1, "a plaintext broker needs no clock: the client runs");
    fake_mqtt_connect();
    int before = fake_mqtt_publish_count();
    for (int i = 0; i < 40; i++) {
        hp_tick();
        hp_settle(100);
    }
    hp_check(fake_ident_made() == 0, "the identity still waits for the clock");
    hp_check(fake_mqtt_publish_count() - before <= 3,
             "and its answers tick mqtt-link without a sample each time (%d publishes in 40 passes)",
             fake_mqtt_publish_count() - before);
    before = fake_mqtt_publish_count();
    hp_advance_ms(60000);
    hp_tick();
    hp_settle(100);
    handed_off();
    hp_check(fake_mqtt_publish_count() - before >= 1, "the next interval samples again (%d publishes)",
             fake_mqtt_publish_count() - before);
    return hp_done("mqtt-link samples once per health interval (plugin)");
}
