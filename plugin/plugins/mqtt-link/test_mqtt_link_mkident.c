/* @req SEC-10
 *
 * Once the link and the clock are up, and not before, mqtt-link has the key, its id and its self-signed certificate
 * made, once, on the worker (asked again every 5 s while the clock is unset, counted); with no clock after 6 asks it
 * makes them without one, the certificate starting at the floor; a panel that has them makes nothing, an unreadable
 * key is never replaced, and no log line holds the key.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_ident.h"
#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"

esp_err_t ident_be_key_der(uint8_t *out, size_t *len);

static void run(int ticks)
{
    for (int i = 0; i < ticks; i++) {
        hp_advance_ms(1000);
        hp_tick();
        hp_settle(100);
    }
}

/* The identity line names at least one and at most `most` waits for the clock or link. */
static bool waits_said(const char *said, unsigned most)
{
    unsigned waits = 0;
    const char *after = said ? strstr(said, ", after ") : NULL;
    return after && sscanf(after, ", after %u waits", &waits) == 1 && waits >= 1 && waits <= most;
}

static void restart(void)
{
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "stops");
    hp_eq_int(plug_start(plug_find("mqtt-link")), ESP_OK, "and starts again, as a reboot would");
}

/* No time source answers (no internet): the identity is made without a clock after 6 asks, kept across a reboot, and
 * a clock arriving later changes nothing. */
static void offline(void)
{
    uint8_t self[CAP_IDENT_SELF_MAX];
    char id[CAP_IDENT_ID_LEN + 1], again[CAP_IDENT_ID_LEN + 1];
    size_t length = sizeof self;

    cap_ident_reset();
    fake_captime_waiting();
    fake_tcp_set_up(ESP_OK);
    int made = fake_ident_made();
    restart();
    run(20);
    hp_eq_int(fake_ident_made(), made, "offline: no key while a time source may still answer");
    run(20);
    hp_eq_int(fake_ident_made(), made + 1, "offline: a key once 6 asks for the clock went unanswered");
    hp_check(cap_ident_id(id) == ESP_OK && cap_ident_self(self, sizeof self, &length) == ESP_OK &&
             memmem(self, length, "260101000000Z", 13), "with its id, the certificate starting at the floor");
    uint8_t request[CAP_IDENT_CSR_MAX];
    size_t request_length = 0;
    hp_check(cap_ident_csr(request, sizeof request, &request_length) == ESP_ERR_INVALID_STATE,
             "and a request still refuses: the floor is not time");
    int signs = fake_ident_signs();
    restart();
    run(3);
    hp_check(cap_ident_id(again) == ESP_OK && !strcmp(id, again) && fake_ident_signs() == signs,
             "a reboot offline: the same id at once, nothing made or signed");
    fake_captime_answers(1800000000);
    run(10);
    length = sizeof self;
    hp_check(cap_ident_id(again) == ESP_OK && !strcmp(id, again) && fake_ident_made() == made + 1 &&
             fake_ident_signs() == signs && cap_ident_self(self, sizeof self, &length) == ESP_OK &&
             memmem(self, length, "260101000000Z", 13), "time arriving later changes neither id nor certificate");
}

int main(void)
{
    uint8_t key[128];
    size_t kl = sizeof key, n = 0;

    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "12345678");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    fake_captime_provide_defaults();
    fake_captime_waiting();

    hp_capture();
    host_log_level = ESP_LOG_VERBOSE;
    hp_check(hp_boot() == 0, "mqtt-link starts");
    run(20);
    hp_eq_int(fake_ident_made(), 0, "no key while the clock is unknown, for the first 20 s");

    fake_captime_answers(1800000000);
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    run(5);
    hp_eq_int(fake_ident_made(), 0, "nor while the clock is known but the link is down (no Wi-Fi: no true entropy)");
    char id[CAP_IDENT_ID_LEN + 1];
    hp_eq_int(cap_ident_id(id), ESP_ERR_NOT_FOUND, "so the panel has no id: nothing stands in for one");

    fake_tcp_set_up(ESP_OK);
    run(70);   /* mqtt-link's link-down backoff spaces its wakeups */
    hp_eq_int(fake_ident_made(), 1, "a key once the link and the clock are up");
    hp_check(cap_ident_id(id) == ESP_OK, "and with it the id");
    hp_check(cap_ident_self(NULL, 0, &n) == ESP_OK && n > 0, "and its self-signed certificate");
    hp_check(cap_ident_state() == CAP_IDENT_KEY_MADE, "which certifies nothing");
    hp_check(fake_mqtt_last_had_password(), "so the broker login stays the password");
    int signs = fake_ident_signs();
    run(70);
    hp_check(fake_ident_made() == 1 && fake_ident_signs() == signs, "made once, not on later ticks");

    restart();
    run(3);
    hp_check(fake_ident_made() == 1 && fake_ident_signs() == signs, "a panel that has both makes nothing");

    hp_check(ident_be_key_der(key, &kl) == ESP_OK, "the key is readable to this test");
    char *said = hp_uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && strstr(said, "identity ") && strstr(said, id), "the id is said once made");
    hp_check(waits_said(said, 30 / 5 + 1),
             "an unset clock is asked again every 5 s, not every pass, and the waits are counted and said");
    hp_check(said && !memmem(said, strlen(said), key, kl), "no log line carries the key");
    free(said);

    hp_check(cap_ident_id_taken() == ESP_OK, "the enrolment service refuses the id: another key holds it");
    hp_capture();
    restart();
    run(70);
    said = hp_uncapture();
    hp_check(said && strstr(said, "refused at enrolment") && strstr(said, id) &&
             !strstr(strstr(said, "refused at enrolment") + 1, "refused at enrolment"),
             "said once on the next boot, naming the id");
    hp_check(fake_ident_made() == 1 && fake_ident_signs() == signs, "and nothing is made or signed again");
    free(said);

    cap_ident_reset();
    fake_ident_pub_fails(ESP_FAIL);
    hp_capture();
    restart();
    run(70);
    said = hp_uncapture();
    hp_check(fake_ident_made() == 1, "an unreadable key is never replaced");
    hp_check(said && strstr(said, "identity not made (ESP_FAIL)") &&
             !strstr(strstr(said, "identity not made") + 1, "identity not made"), "and said once, not retried");
    free(said);
    fake_ident_pub_fails(ESP_OK);

    offline();
    return hp_done("mqtt-link has the panel's identity made once it is online (plugin)");
}
