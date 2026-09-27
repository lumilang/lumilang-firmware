/* @req DEV-16
 *
 * A provisioned uri with no id is refused whole, never mixed with the
 * build's id (HOST_ONLY_DEFS' host-test).
 */
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    hp_boot();
    hp_advance_ms(1000);
    hp_tick();
    hp_eq_int(fake_mqtt_init_calls(), 0, "half-provisioned: no client at all");
    const char *link = cap_control_link_get();
    hp_check(link && strstr(link, "not provisioned"),
             "and the settings sheet says why (was: %s)", link ? link : "(none)");

    return hp_done("mqtt-link refuses a half-provisioned broker (plugin)");
}
