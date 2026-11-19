/* @req PLG-93
 * What every lumilang-remote test shares: the topic of a leaf, the UI passes and the worker's turns (what the UI task
 * handed mqtt-link is enqueued), and the last publish. One copy; each test file includes it.
 */
#include <stdio.h>

#include "fakes.h"
#include "hostplug.h"

#define TOPIC(leaf) "disp/" FAKE_IDENT_ID "/dn/lumilang/" leaf

static inline void handed_off(void)
{
    for (int round = 0; round < 2; round++) {
        hp_tick();
        hp_settle(100);
    }
}

static inline void pass(void)
{
    hp_advance_ms(1000);
    handed_off();
}

static inline const char *last(void)
{
    handed_off();
    return fake_mqtt_last_publish_payload();
}

static inline const char *last_topic(void)
{
    handed_off();
    return fake_mqtt_last_publish_topic();
}
