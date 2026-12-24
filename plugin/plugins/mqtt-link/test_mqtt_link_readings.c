/* @req PLG-184 @req DEV-68
 *
 * An image whose readings are sent on change (it composes the `reading` capability, or reads motion or presence): when the panel
 * says one moved, up/env goes out at once, retained, with whatever ctrl_env() says.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
/* host-def: -DPANEL_READINGS=1 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_boot.h"

static void (*s_watcher)(void);
static const char *s_env = "{\"temp_c\":21.50,\"presence\":false}";

bool ctrl_env(char *out, size_t size);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
void presence_watcher_set(void (*watcher)(void));

bool ctrl_env(char *out, size_t size)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for (ctrl_env, ctrl_input)
{
    return snprintf(out, size, "%s", s_env) < (int) size;
}

void presence_watcher_set(void (*watcher)(void))
{
    s_watcher = watcher;
}

int main(void)
{
    connect_link();
    char topic[96];
    snprintf(topic, sizeof topic, "disp/%s/up/env", cap_mqtt_id());
    handed_off();
    hp_check(s_watcher != NULL, "the link watches what the panel sends on change");
    s_env = "{\"temp_c\":21.50,\"presence\":true}";
    s_watcher();
    handed_off();
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(topic, &qos, &retain);
    hp_check(said && !strcmp(said, s_env) && retain == 1, "a presence that changed is on up/env at once, retained (was: %s)", said ? said : "(none)");
    return hp_done("mqtt-link sends a reading that changed at once (plugin)");
}
