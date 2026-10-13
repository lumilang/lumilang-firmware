/*
 * @req DEV-29
 *
 * PROD-BLOCKER - the console's setup line over the debug broker: dn/setup/line
 * and dn/setup/restore in, up/setup out. Behind exactly what a pushed image is
 * (panel_ota_mqtt.h): PANEL_MQTT_OTA, the dn/ota/approve approval, the
 * `server` credential; refused, like RESTART, while an image is on probation.
 * What it stores is a proposal the glass confirms or reverts (screen_confirm.c, @req HW-73); the verdict is said
 * on up/setup once the broker is reached.
 */
#include "panel_setup_mqtt.h"

#include <string.h>

#if defined(ESP_PLATFORM) && defined(PANEL_MQTT_OTA)

#include <stdio.h>

#include "esp_log.h"

#include "panel.h"
#include "panel_ota_mqtt.h"
#include "screen_confirm.h"

static const char *TAG = "setupmqtt";

static struct {
    char base[64];              /* disp/<id>/dn/setup/ */
    char filter[65];            /* base + '+' */
    size_t basen;
    panel_setup_mqtt_say_t say;
    bool line;                  /* the message being assembled is a line, not a restore */
    bool keep;                  /* dn/setup/keep: a lab bench answers the glass's test */
    bool ours;                  /* the message being assembled is on our subtree */
    char text[512];
    int textn;
    bool over;
} s;

static void say(const char *line)
{
    if (s.say) {
        s.say(line);
    }
}

static void refuse(const char *why, const char *note)
{
    char out[320];
    snprintf(out, sizeof(out), "{\"t\":\"setup\",\"stored\":false,\"err\":\"%s\",\"note\":\"%s\"}", why, note);
    say(out);
}

/* The verdict screen_confirm.c left (a JSON line, NVS setuprvt/why), said once. */
void panel_setup_mqtt_connected(void)
{
    char note[160];
    if (s.say && panel_nvs_text_get("setuprvt", "why", note, sizeof(note))) {
        say(note);
        panel_nvs_erase("setuprvt", "why");
    }
}

bool panel_setup_mqtt_available(void) { return true; }
const char *panel_setup_mqtt_filter(void) { return s.filter; }

void panel_setup_mqtt_bind(const char *device_id, panel_setup_mqtt_say_t fn)
{
    if (s.filter[0]) {
        return;
    }
    if ((size_t) snprintf(s.base, sizeof(s.base), "disp/%s/dn/setup/", device_id) >= sizeof(s.base)) {
        ESP_LOGE(TAG, "device id too long for dn/setup - not subscribed");
        s.base[0] = '\0';
        return;
    }
    s.say = fn;
    s.basen = strlen(s.base);
    memcpy(s.filter, s.base, s.basen);
    memcpy(s.filter + s.basen, "+", 2);
}

/* The gates, in panel_ota_mqtt.c's order; true when the line may run. */
static bool may_run(void)
{
    if (strcmp(panel_ota_mqtt_approval(), "approved") != 0) {
        refuse("not an approved development board",
               "a configuration is taken over MQTT only by a board enrolled through dn/ota/approve, "
               "the same approval a pushed image needs. Nothing was changed.");
        return false;
    }
    if (panel_ota_unconfirmed() || panel_ota_in_progress()) {
        refuse("an image is on probation or being installed",
               "this ends in a restart, which would roll the image back. Wait until it is confirmed.");
        return false;
    }
    return true;
}

/* The verb a message's first piece names; false when it is refused. */
static bool first_piece(const char *verb, size_t vn, bool retained)
{
    s.textn = 0;
    s.over = false;
    s.line = vn == 4 && !memcmp(verb, "line", 4);
    if (retained) {
        /* Applied on every reconnect, and every one ends in a restart. */
        refuse("a retained message", "a setup line is acted on once; publish it without the retain "
                                     "flag, and clear the retained one with an empty retained publish.");
        return false;
    }
    s.keep = vn == 4 && !memcmp(verb, "keep", 4);
    if (!s.line && !s.keep && !(vn == 7 && !memcmp(verb, "restore", 7))) {
        refuse("not a setup verb", "dn/setup/line carries a setup line, dn/setup/restore puts the "
                                   "previous configuration back, dn/setup/keep answers its test on a lab image.");
        return false;
    }
    return true;
}

bool panel_setup_mqtt_data(const char *topic, int topic_len, const char *data, int data_len, int offset, int total,
                           bool retained)
{
    if (offset == 0) {
        s.ours = topic && s.basen && (size_t) topic_len > s.basen && !memcmp(topic, s.base, s.basen);
        if (!s.ours) {
            return false;
        }
        s.ours = first_piece(topic + s.basen, (size_t) topic_len - s.basen, retained);
        if (!s.ours) {
            return true;   /* ours, and refused */
        }
    } else if (!s.ours) {
        return false;
    }
    if (!panel_ota_mqtt_assemble_text(s.text, sizeof(s.text), &s.textn, &s.over, data, data_len, offset, total)) {
        return true;   /* more to come */
    }
    s.ours = false;
    if (s.over) {
        refuse("line too long", "a setup line is at most 511 bytes. Nothing was changed.");
    } else if (s.keep) {
        panel_confirm_command("keep");   /* @req HW-73: a lab bench, refused on a published image */
    } else if (may_run()) {
        /* Does not return when it stores: it restarts into the configuration. */
        panel_setup_remote(s.line ? s.text : "restore", say);
    }
    return true;
}

#else /* not a PANEL_MQTT_OTA image: none of the above is linked */

void panel_setup_mqtt_connected(void) {}
bool panel_setup_mqtt_available(void) { return false; }
const char *panel_setup_mqtt_filter(void) { return ""; }
void panel_setup_mqtt_bind(const char *device_id, panel_setup_mqtt_say_t fn)
{
    (void) device_id;
    (void) fn;
}
bool panel_setup_mqtt_data(const char *topic, int topic_len, const char *data, int data_len, int offset, int total,
                           bool retained)
{
    (void) topic; (void) topic_len; (void) data; (void) data_len; (void) offset; (void) total; (void) retained;
    return false;
}

#endif
