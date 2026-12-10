/* @req OTA-20
 *
 * dn/confirm: the owner's word that the running image works. The core confirms and answers; the answer goes out on
 * up/confirm, unretained; a retained one is the broker replaying an old order and is ignored. Who may write the topic is
 * the broker's ACL (tools/brokercheck.py), not this plugin's.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

static int s_asks;
static bool s_probation = true;

bool ctrl_confirm_image(char *reply, size_t size);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)

bool ctrl_confirm_image(char *reply, size_t size)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    s_asks++;
    snprintf(reply, size, s_probation ? "confirmed 1.2.3" : "already confirmed");
    s_probation = false;
    return true;
}

int main(void)
{
    connect_link();
    char down[96], up[96];
    snprintf(down, sizeof down, "disp/%s/dn/confirm", cap_mqtt_id());
    snprintf(up, sizeof up, "disp/%s/up/confirm", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(down), 1, "dn/confirm is subscribed at QoS 1");

    fake_mqtt_deliver(down, "confirm");
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(up, &qos, &retain);
    hp_check(s_asks == 1 && said && !strcmp(said, "confirmed 1.2.3") && retain == 0,
             "an image on probation is confirmed and up/confirm names its version (said: %s)", said ? said : "(none)");
    fake_mqtt_deliver(down, "confirm");
    said = fake_mqtt_published(up, NULL, NULL);
    hp_check(s_asks == 2 && said && !strcmp(said, "already confirmed"), "a second word says the image was already confirmed (said: %s)", said ? said : "(none)");

    s_asks = 0;
    fake_mqtt_deliver_retained(down, "confirm");
    hp_eq_int(s_asks, 0, "a retained one is ignored, never asked of the core");
    char control_topic[96];
    snprintf(control_topic, sizeof control_topic, "disp/%s/dn/ctrl", cap_mqtt_id());
    fake_mqtt_deliver(control_topic, "CONFIRM");
    hp_eq_int(s_asks, 0, "and the shared control channel has no such verb: the core is not asked");
    return hp_done("mqtt-link takes the owner's confirm (plugin)");
}
