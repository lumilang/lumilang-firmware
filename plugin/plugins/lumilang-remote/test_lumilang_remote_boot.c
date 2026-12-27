/* @req UI-210
 * Reaching the broker at boot keeps the panel's boot screen; the first other view ends it for the rest of the boot.
 */
#include <string.h>

#include "plug.h"
#include "fakes.h"
#include "hostplug.h"

static void shows(const char *id, const char *what)
{
    hp_advance_ms(1000);   /* mqtt-link asks the network at most once a second */
    hp_tick();
    hp_check(hp_doc() && strstr(hp_doc(), id), "%s (was: %.60s)", what, hp_doc() ? hp_doc() : "nothing");
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    hp_open("lumilang-remote");
    shows("\"boot\"", "reaching the broker at boot: the panel's boot screen");
    fake_mqtt_connect();
    shows("remote.demo", "connected with no document: the demo replaces it");
    fake_mqtt_disconnect();
    shows("remote.wait", "a drop after that: the setup screen, not the boot screen again");
    return hp_done("lumilang-remote boot screen (plugin)");
}
