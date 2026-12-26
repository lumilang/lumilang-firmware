/* @req WEB-16
 *
 *
 * An install link's claim proves the panel to Home Assistant: sent in a
 * non-retained announce on every connect until dn/claim answers, then erased
 * from keep and never sent again; never retained, never printed.
 * test_mqtt_link_keep.c: a panel without a claim sends none.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"

#define CLAIM "q8Jd0-4a_Xw2mLp7VbN3sQ"
#define LOGIN "disp/" FAKE_IDENT_ID "/dn/login"
#define ANNOUNCE "disp/" FAKE_IDENT_ID "/up/announce"

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_ident_provision();
    fake_keep_seed("mqtt-link", "uri", "ws://192.168.1.10:8123/api/lumilang/mqtt");
    fake_keep_seed("mqtt-link", "id", "df-3fa9c1d2");
    fake_keep_seed_secret("mqtt-link", "pass", "minted");
    fake_keep_seed_secret("mqtt-link", "claim", CLAIM);
    host_log_level = ESP_LOG_VERBOSE;
    hp_capture();
    hp_boot();
    hp_advance_ms(1000);
    hp_tick();
    fake_mqtt_connect();
    fake_mqtt_disconnect();
    fake_mqtt_connect();
    char *said = hp_uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && !strstr(said, CLAIM), "nothing mqtt-link printed carries the claim (BIZ-4)");
    free(said);

    int retain = -1;
    const char *live = fake_mqtt_published(ANNOUNCE, NULL, &retain);
    const char *kept = fake_mqtt_published_retained(ANNOUNCE);
    hp_check(live && strstr(live, "\"claim\":\"" CLAIM "\"}") && retain == 0,
             "the claim goes up in an announce the broker does not keep, on every connect (was: %s)",
             live ? live : "(none)");
    hp_check(kept && !strstr(kept, "claim"), "the retained announce carries no claim (was: %s)", kept ? kept : "(none)");
    hp_check(live && kept && !strncmp(live, kept, strlen(kept) - 1), "and is otherwise the same announce");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/" FAKE_IDENT_ID "/dn/claim", "Home Assistant's answer is listened for");

    /* The link's password stood in a browser's address: a new one comes first, then the answer. @req SEC-36 */
    bool secret = false;
    fake_mqtt_deliver_retained(LOGIN, "{\"password\":\"old news\"}");
    fake_mqtt_deliver(LOGIN, "{\"password\":\"\"}");
    fake_mqtt_deliver(LOGIN, "not json");
    hp_eq_str(fake_keep_peek("mqtt-link", "pass", &secret), "minted", "a retained, an empty and a broken password are not taken");
    fake_mqtt_deliver(LOGIN, "{\"password\":\"fresh\"}");
    hp_eq_str(fake_keep_peek("mqtt-link", "pass", &secret), "fresh", "the new password is kept");
    hp_check(secret, "as a secret");
    int clients = fake_mqtt_init_calls();
    hp_tick();
    hp_eq_int(fake_mqtt_init_calls(), clients, "with the claim still open the session stays: the answer comes on it");
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/claim", "{\"adopted\":true}");
    hp_check(fake_keep_peek("mqtt-link", "claim", NULL) == NULL, "answered, the claim is erased from keep");
    hp_check(fake_mqtt_unsubscribe_count() > 0, "and dn/claim is let go");
    hp_tick();
    hp_advance_ms(1000);
    hp_tick();
    hp_eq_int(fake_mqtt_init_calls(), clients + 1, "then the panel signs in anew, so the link's password ends");
    int before = fake_mqtt_publish_count();
    fake_mqtt_connect();
    live = fake_mqtt_published(ANNOUNCE, NULL, &retain);
    hp_check(fake_mqtt_publish_count() > before && live && !strstr(live, "claim") && retain == 1,
             "and never sent again: only the retained announce (was: %s)", live ? live : "(none)");
    fake_mqtt_deliver(LOGIN, "{\"password\":\"stranger\"}");
    hp_eq_str(fake_keep_peek("mqtt-link", "pass", &secret), "fresh", "with no claim open nobody changes the password");
    return hp_done("mqtt-link proves an install link with its claim (plugin)");
}
