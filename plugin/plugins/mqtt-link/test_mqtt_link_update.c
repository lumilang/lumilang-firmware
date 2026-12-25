/* @req OTA-24
 *
 * dn/update: a server's offer of a signed update manifest url. The core is asked with the url and a progress function
 * whose steps go out on up/update as "<percent> <state>", unretained; the core's refusal is said there too. The server's
 * word that it manages the panel, and an empty one, reach the core as they are; the core answers them NULL.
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
static char s_url[256];
static const char *s_refusal;
static void (*s_progress)(int percent, const char *state);

const char *ctrl_update_offer(const char *url, void (*progress)(int percent, const char *state));   // namecheck: ok the ctrl_ seam names every core answer a capability asks for

const char *ctrl_update_offer(const char *url, void (*progress)(int percent, const char *state))   // namecheck: ok the ctrl_ seam names every core answer a capability asks for
{
    s_asks++;
    snprintf(s_url, sizeof s_url, "%s", url);
    s_progress = progress;
    return s_refusal;
}

int main(void)
{
    connect_link();
    char down[96], up[96];
    snprintf(down, sizeof down, "disp/%s/dn/update", cap_mqtt_id());
    snprintf(up, sizeof up, "disp/%s/up/update", cap_mqtt_id());
    hp_eq_int(fake_mqtt_subscribe_qos(down), 1, "dn/update is subscribed at QoS 1");

    const char *offer = "http://192.0.2.7:8123/api/lumilang/firmware/abc/firmware.json";
    fake_mqtt_deliver(down, offer);
    hp_check(s_asks == 1 && !strcmp(s_url, offer) && s_progress, "the core is asked with the url as sent (asked: %s)", s_url);
    s_progress(35, "downloading");   /* from the OTA task: handed to the worker */
    hp_settle(100);
    int qos = -1, retain = -1;
    const char *said = fake_mqtt_published(up, &qos, &retain);
    hp_check(said && !strcmp(said, "35 downloading") && retain == 0, "a step goes out on up/update, unretained (said: %s)",
             said ? said : "(none)");

    s_refusal = "this image checks no signature";
    fake_mqtt_deliver(down, offer);
    said = fake_mqtt_published(up, NULL, NULL);
    hp_check(said && !strcmp(said, "0 this image checks no signature"), "the core's refusal is said (said: %s)",
             said ? said : "(none)");

    s_asks = 0;
    s_refusal = NULL;
    int before = fake_mqtt_publish_count();
    fake_mqtt_deliver_retained(down, "managed");
    hp_check(s_asks == 1 && !strcmp(s_url, "managed"), "the retained word reaches the core as it is");
    fake_mqtt_deliver(down, "");
    hp_check(s_asks == 2 && !s_url[0], "an empty one, the word cleared, reaches it empty");
    hp_eq_int(fake_mqtt_publish_count(), before, "and neither is answered");

    char longer[300];
    memset(longer, 'a', sizeof longer - 1);
    longer[sizeof longer - 1] = '\0';
    fake_mqtt_deliver(down, longer);
    said = fake_mqtt_published(up, NULL, NULL);
    hp_check(s_asks == 2 && said && !strcmp(said, "0 the offer's url is too long"), "a url too long is refused, not dropped (said: %s)",
             said ? said : "(none)");
    return hp_done("mqtt-link takes a server's update offer (plugin)");
}
