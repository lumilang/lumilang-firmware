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
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

/* What the settings sheet would show - cap_control.c's own storage, compiled
 * into this tier unchanged, which is the same thing ui_settings.c reads
 * through ctrl_link_state() on a board. @req NET-3 */
static void link_contains(const char *needle, const char *what)
{
    const char *n = cap_control_link_get();
    hp_check(n && strstr(n, needle), "%s (link state was: %s)",
             what, n ? n : "(none)");
}

static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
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
        if (attempt < 5) {
            /* The count is the point of the line while it is still trying:
             * `retrying (1/5)` and `retrying (4/5)` want different patience
             * from whoever is reading it. Overwritten each time rather than
             * accumulated - the sheet shows where the link is, not how it
             * got there. @req NET-3 */
            char want[16];
            snprintf(want, sizeof(want), "(%d/5)", attempt);
            link_contains(want, "the sheet counts the attempts while they "
                                "are still worth waiting through");
        }
    }
    link_contains("failed", "retries spent, and the settings sheet says so");
    link_contains("5 tries", "and says how many it took, because this line "
                             "has just overwritten the one carrying the "
                             "count and \"gave up after five\" and "
                             "\"refused once\" are different faults");

    /* Not on the console strip, and this is the case that made the difference
     * worth having. A board whose client never starts is a board that would
     * otherwise carry `mqtt failed: ESP_FAIL` over whatever app is showing
     * for the rest of the boot - permanently, because nothing retries after
     * this point. NET-3's strip is for what is being done to a network
     * through this panel; this is the panel's own plumbing and it is read
     * where somebody goes to ask. @req NET-3 */
    hp_eq_int(fake_control_note_count(), 0,
              "and paints nothing over the app: five failed starts and a "
              "give-up contributed no console note at all");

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
