/* @req DEV-42
 *
 * A core with no output (cap_control's weak answers stand): mqtt-link subscribes to no dn/out/+ and says no up/out.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

int main(void)
{
    connect_link();
    char topic[96], up[96];
    snprintf(topic, sizeof topic, "disp/%s/dn/out/+", cap_mqtt_id());
    snprintf(up, sizeof up, "disp/%s/up/out", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(topic), -1, "no dn/out/+ is subscribed");
    hp_check(fake_mqtt_published(up, NULL, NULL) == NULL, "and no up/out is said");
    return hp_done("mqtt-link on a core with no output (plugin)");
}
