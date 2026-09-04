/* @req PLAB-20
 * @req DEV-13
 *
 * The other half of test_mqtt_link.c: a client that never manages to start.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 *
 * Separate process, separate boot - test_mqtt_link.c already exercises a
 * link that recovers after two failures, and this one needs the retries to
 * run out instead, which is a different end state (the plugin stops trying
 * and waits for a person) rather than a variation on the same one.
 */
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

static void note_contains(const char *needle, const char *what)
{
    const char *n = fake_control_last_note();
    hp_check(n && strstr(n, needle), "%s (note was: %s)", what, n ? n : "(none)");
}

static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    /* Exactly MQTT_LINK_START_RETRY_MAX failures - the shape of the
     * incident this test is named for: "link is up but the client would
     * not start" (ESP_FAIL), on dlc35010r, five times running. */
    fake_mqtt_start_fail(5, ESP_FAIL);
    hp_boot();

    for (int attempt = 1; attempt <= 5; attempt++) {
        wait_tick();
        hp_eq_int(fake_mqtt_start_calls(), attempt,
                  "one more start() attempt per wakeup");
        hp_eq_int(fake_mqtt_live_clients(), 0,
                  "a client that failed to start is destroyed, not leaked");
    }
    note_contains("failed", "retries spent, and the console says so");

    /* Retries are spent: plug_every(0) should have dropped the wakeup, so a
     * further tick does not try again. A plugin that kept retrying forever
     * after being told to stop would be a different, quieter incident than
     * the one this loop exists to fix. */
    wait_tick();
    hp_eq_int(fake_mqtt_start_calls(), 5,
              "no sixth attempt - MQTT_LINK_START_RETRY_MAX stops the loop "
              "rather than spinning on an answer that will not change");
    hp_eq_int(fake_mqtt_init_calls(), 5,
              "and no client was even allocated for the attempt that did "
              "not happen");

    return hp_done("mqtt-link gives up cleanly (plugin)");
}
