#pragma once
/* @req PLAB-20
 * What mqtt-link's tests share: a plaintext broker provisioned into keep, a link that is up, a clock that waits and a key already made. */
#include "fakes.h"
#include "hostplug.h"

static inline void provision_plaintext_broker(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtt://203.0.113.7:1883");
    fake_keep_seed("mqtt-link", "id", "12345678");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    fake_captime_provide_defaults();
    fake_captime_waiting();
    fake_ident_provision();   /* a panel past its first boot: its id needs no clock */
}

/* Provisioned, started, three ticks on and connected: the state a subscription or a retained publish is judged in. */
static inline void connect_link(void)
{
    provision_plaintext_broker();
    hp_check(hp_boot() == 0, "mqtt-link starts");
    for (int pass = 0; pass < 3; pass++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
    fake_mqtt_connect();
}

/* UI passes and the worker's turns until what the UI task handed off is enqueued; the second pass is for a hand-off
 * queued behind the link's identity job. @req PLG-93 */
static inline void handed_off(void)
{
    for (int pass = 0; pass < 2; pass++) {
        hp_tick();
        hp_settle(100);
    }
}
