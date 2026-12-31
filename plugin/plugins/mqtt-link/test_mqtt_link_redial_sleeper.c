/* @req DEV-13 @req PWR-2
 *
 * A panel that sleeps is awake a few minutes: its fast redials run for 10 s only, then every 10 s, so a server that
 * is away costs a battery panel's radio a dial in ten seconds, not one a second.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_redial.h"

bool core_power_config(const char *json, size_t length);
int core_sleep_kind(void);
void core_link_event(int event);

int core_sleep_kind(void) { return CAP_CONTROL_SLEEP_FIRST; }
void core_link_event(int event) { (void) event; }
bool core_power_config(const char *json, size_t length) { (void) json; (void) length; return true; }

int main(void)
{
    boot_paired();
    int64_t first = hp_now_ms();
    int dials = 0;
    while (hp_now_ms() - first < 60000) {
        fake_mqtt_transport_error();
        int waited = until_redial(30000);
        hp_check(waited > 0, "a redial comes");
        dials += waited > 0;
    }
    hp_check(dials >= 8 && dials <= 20, "a sleeper dials 8 to 20 times in its first minute, not 60 (%d)", dials);
    return hp_done("mqtt-link redials a sleeper's server slowly (plugin)");
}
