/* @req DEV-16
 * @req BIZ-4
 *
 * A broker provisioned into `keep` wins over the build's defines
 * (HOST_ONLY_DEFS' host-test URI here). test_mqtt_link_halfkept.c: the refusal.
 *
 *     python3 plugin/host/harness.py test mqtt-link
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "esp_log.h"
#include "fakes.h"
#include "hostplug.h"

static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

/* Everything this process prints (ESP_LOG to stderr, @@ lines to stdout)
 * lands in one file until uncapture() returns it. BIZ-4: the secret must
 * never be in it. Reassigning the streams is glibc's, which the host is. */
static FILE *s_cap, *s_out, *s_err;

static void capture(void)
{
    fflush(stdout);
    fflush(stderr);
    s_cap = tmpfile();
    s_out = stdout;
    s_err = stderr;
    stdout = stderr = s_cap;
}

static char *uncapture(void)
{
    fflush(s_cap);
    stdout = s_out;
    stderr = s_err;
    long n = ftell(s_cap);
    char *out = calloc(1, (size_t) n + 1);
    rewind(s_cap);
    if (out && fread(out, 1, (size_t) n, s_cap) != (size_t) n) out[0] = '\0';
    fclose(s_cap);
    return out;
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_keep_seed("mqtt-link", "uri", "mqtts://203.0.113.7:31204");
    fake_keep_seed("mqtt-link", "id", "android-1");
    fake_keep_seed("mqtt-link", "cn", "mosquitto.example.internal");
    fake_keep_seed_secret("mqtt-link", "pass", "s3cret");
    host_log_level = ESP_LOG_VERBOSE;     /* every level a device could send */
    capture();
    hp_boot();
    wait_tick();
    fake_mqtt_connect();
    hp_advance_ms(61000);
    hp_tick();                            /* a health publish */
    char *said = uncapture();
    host_log_level = ESP_LOG_WARN;
    hp_check(said && strstr(said, "broker from keep, id android-1"),
             "the capture saw mqtt-link's own log lines");
    hp_check(said && !strstr(said, "s3cret"),
             "and nothing mqtt-link printed carries the secret (BIZ-4)");
    free(said);

    hp_eq_str(fake_mqtt_last_uri(), "mqtts://203.0.113.7:31204",
              "dials the provisioned broker, not the build's");
    hp_eq_str(fake_mqtt_last_username(), "android-1",
              "authenticates as the provisioned id");
    hp_eq_str(fake_mqtt_last_common_name(), "mosquitto.example.internal",
              "and verifies the certificate against the provisioned name");
    hp_eq_str(cap_mqtt_id(), "android-1", "cap_mqtt's id is the provisioned one");

    hp_eq_str(fake_mqtt_last_subscribe_topic(), "disp/android-1/dn/ctrl",
              "the control channel lives under the provisioned id");

    return hp_done("mqtt-link takes its broker from keep (plugin)");
}
