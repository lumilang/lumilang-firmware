/* @req DEV-47
 *
 * A core that dims: the announce says so, up/brightness carries the level retained on connect and the moment it moves,
 * and dn/brightness (a whole number from 1 to 100, never retained) reaches the core. test_mqtt_link.c holds the core that
 * cannot dim: announce false, no up/brightness, and a level sent to it changes nothing.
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

static void (*s_watcher)(void);
static int s_level = 70, s_asked = -1, s_asks;

int ctrl_backlight(void);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
bool ctrl_backlight_set(int level);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
void presence_watcher_set(void (*watcher)(void));

int ctrl_backlight(void)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    return s_level;
}

bool ctrl_backlight_set(int level)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    s_asks++;
    if (level < 1 || level > 100) {
        return false;
    }
    s_asked = level;
    return true;
}

void presence_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

int main(void)
{
    connect_link();
    char down[96], up[96], announce[96];
    snprintf(down, sizeof down, "disp/%s/dn/brightness", cap_mqtt_id());
    snprintf(up, sizeof up, "disp/%s/up/brightness", cap_mqtt_id());
    snprintf(announce, sizeof announce, "disp/%s/up/announce", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(down), 1, "dn/brightness is subscribed at QoS 1");
    const char *said = fake_mqtt_published(announce, NULL, NULL);
    hp_check(said && strstr(said, "\"brightness\":true"), "the announce says the panel dims (was: %s)", said ? said : "(none)");
    int qos = -1, retain = -1;
    said = fake_mqtt_published(up, &qos, &retain);
    hp_check(said && !strcmp(said, "70") && qos == 1 && retain == 1, "up/brightness goes out retained on connect, the level as the core has it");

    handed_off();   /* the link's first pass after the connect: its own samples */
    int before = fake_mqtt_publish_count();
    s_watcher();
    handed_off();
    int health_alone = fake_mqtt_publish_count() - before;   /* the watcher also says health */
    s_level = 40;
    before = fake_mqtt_publish_count();
    s_watcher();
    handed_off();
    said = fake_mqtt_published(up, NULL, NULL);
    hp_check(fake_mqtt_publish_count() == before + health_alone + 1 && said && !strcmp(said, "40"), "a level that moved is said at once, by the presence watcher");
    before = fake_mqtt_publish_count();
    s_watcher();
    handed_off();
    hp_eq_int(fake_mqtt_publish_count() - before, health_alone, "and the same level is not said twice");

    fake_mqtt_deliver(down, "25");
    hp_check(s_asked == 25, "a level sent on dn/brightness reaches the core");
    s_asked = -1;
    s_asks = 0;
    const char *refused[] = {"0", "101", "-3", "abc", "", "50x", "40.5", "12345678", " "};
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        fake_mqtt_deliver(down, refused[index]);
    }
    hp_check(s_asked == -1, "no level outside 1-100, no word and no fraction is taken (core asked %d times)", s_asks);
    fake_mqtt_deliver_retained(down, "30");
    hp_check(s_asked == -1, "a retained one is the broker replaying an old order and is ignored");
    return hp_done("mqtt-link carries the backlight level (plugin)");
}
