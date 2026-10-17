#pragma once
/* @req PLAB-20
 * What mqtt-link's tests share: a plaintext broker provisioned into keep, a link that is up and a clock that waits. */
#include "fakes.h"

static inline void provision_plaintext_broker(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtt://203.0.113.7:1883");
    fake_keep_seed("mqtt-link", "id", "12345678");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    fake_captime_provide_defaults();
    fake_captime_waiting();
}
