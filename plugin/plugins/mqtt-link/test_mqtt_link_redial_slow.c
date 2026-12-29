/* @req DEV-13
 *
 * A dial that ran out its 4 s may have been upgraded by the server just as the panel gave up, and the server counts
 * such a socket as a silent CONNECT (five in a minute shut the address out for ten minutes, SEC-36): the fifth start
 * of dials like that waits until the first is a minute old. Dials that fail at once are not held (test_mqtt_link_redial.c).
 */
#include <stdio.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_redial.h"

/* The running dial ran 4 s and was given up. */
static void dial_runs_out(void)
{
    for (int step = 0; step < 82; step++) {
        hp_advance_ms(50);
        hp_tick();
    }
    fake_mqtt_transport_error();
}

int main(void)
{
    boot_paired();
    int64_t first = hp_now_ms() - 1000;   /* the first dial began at boot */
    for (int dial = 0; dial < 3; dial++) {
        dial_runs_out();
        int waited = until_redial(30000);
        hp_check(waited >= 750 && waited <= 1400, "dial %d ran out: asked again in about a second (%d)", dial + 1, waited);
    }
    dial_runs_out();                      /* the fourth in 15 s */
    int waited = until_redial(70000);
    int64_t since = hp_now_ms() - first;
    hp_check(waited > 0 && since >= 59000 && since <= 63000,
             "the fifth start waits until the first dial is a minute old (%d ms after it)", (int) since);
    dial_runs_out();                      /* the fifth ran out too: the sixth waits for the second to be a minute old */
    waited = until_redial(20000);
    since = hp_now_ms() - first;
    hp_check(waited > 0 && since >= 64000, "the sixth start comes a minute after the second (%d ms after the first)", (int) since);
    return hp_done("mqtt-link holds dials that ran out their time to four a minute (plugin)");
}
