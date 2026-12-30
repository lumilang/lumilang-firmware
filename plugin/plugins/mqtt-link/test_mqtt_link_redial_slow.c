/* @req DEV-13
 *
 * A dial is left open 15 s, so a server that was stopped or busy answers it the moment it is back. One that ran out
 * its time may have been upgraded by the server just as the panel gave up, and the server counts such a socket as a
 * silent CONNECT (five in a minute shut the address out for ten minutes, SEC-36): dials that all run out their 15 s
 * never start more than four in any minute, and a lost session starts afresh.
 */
#include <stdio.h>

#include "cap_mqtt.h"
#include "fakes.h"
#include "hostplug.h"
#include "test_mqtt_link_redial.h"

#define STARTS 40

int main(void)
{
    boot_paired();
    hp_eq_int(fake_mqtt_last_timeout_ms(), 15000, "a dial is left open 15 s");
    int64_t started[STARTS + 1];
    int count = 0;
    started[count++] = hp_now_ms() - 1000;               /* the first dial began at boot */
    while (count < STARTS) {
        int64_t waited_until = hp_now_ms() + 15000;
        while (hp_now_ms() < waited_until) {             /* the dial runs its 15 s ... */
            hp_advance_ms(50);
            hp_tick();
        }
        fake_mqtt_transport_error();                     /* ... and is given up */
        if (until_redial(30000) < 0) {
            break;
        }
        started[count++] = hp_now_ms();
    }
    hp_check(count == STARTS, "the dials keep coming (%d)", count);
    int most = 0;
    for (int first = 0; first < count; first++) {        /* starts inside any 60 s from a start: the server's window */
        int inside = 0;
        for (int next = first; next < count && started[next] - started[first] < 60000; next++) {
            inside++;
        }
        most = inside > most ? inside : most;
    }
    hp_check(most <= 4, "never more than four dials that ran out their time in a minute (%d)", most);
    hp_check(most >= 3, "and no slower than they need be (%d)", most);

    fake_mqtt_connect();                                 /* a session lost starts the fast count afresh */
    fake_mqtt_subscribed();
    hp_advance_ms(1000);
    hp_tick();
    fake_mqtt_disconnect();
    int waited = until_redial(5000);
    hp_check(waited > 0 && waited < 1400, "after a session, a lost link is redialed in a second (%d)", waited);
    return hp_done("mqtt-link leaves a dial open and never starts five in a minute (plugin)");
}
