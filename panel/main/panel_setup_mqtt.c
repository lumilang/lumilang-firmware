/*
 * @req DEV-29
 *
 * PROD-BLOCKER - the console's setup line over the debug broker: dn/setup/line
 * and dn/setup/restore in, up/setup out. Behind exactly what a pushed image is
 * (panel_ota_mqtt.h): PANEL_MQTT_OTA, the dn/ota/approve approval, the
 * `server` credential; refused, like RESTART, while an image is on probation.
 * What it stores is on trial: no broker within PANEL_SETUP_REVERT_S of a boot,
 * or PANEL_SETUP_REVERT_BOOTS boots without one, puts the previous one back.
 */
#include "panel_setup_mqtt.h"

#include <string.h>

#if defined(ESP_PLATFORM) && defined(PANEL_MQTT_OTA)

#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "panel.h"
#include "panel_ota_mqtt.h"

static const char *TAG = "setupmqtt";

#ifndef PANEL_SETUP_REVERT_S
#define PANEL_SETUP_REVERT_S 300
#endif
#ifndef PANEL_SETUP_REVERT_BOOTS
#define PANEL_SETUP_REVERT_BOOTS 3
#endif

static struct {
    char base[64];              /* disp/<id>/dn/setup/ */
    char filter[65];            /* base + '+' */
    size_t basen;
    panel_setup_mqtt_say_t say;
    bool line;                  /* the message being assembled is a line, not a restore */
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

/* A stored id as a JSON string's bytes: the probe or an old image may have written anything. */
static void plain(char *s)
{
    for (; *s; s++) {
        *s = (unsigned char) *s < 0x20 || *s == '"' || *s == '\\' ? '.' : *s;
    }
}

/* Put the previous configuration back and restart into it. */
static void revert(const char *why)
{
    char id[32] = "";
    esp_err_t e = panel_config_restore(id, sizeof(id));
    plain(id);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "%s, and there is no previous configuration to put back", why);
        panel_config_revert_arm(false);
        return;
    }
    char note[96];
    snprintf(note, sizeof(note), "%s; back on %s", why, id[0] ? id : "no configuration");
    panel_config_revert_note(note);
    ESP_LOGW(TAG, "configuration from MQTT reverted: %s - restarting", note);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

static void revert_task(void *arg)
{
    (void) arg;
    vTaskDelay(pdMS_TO_TICKS(PANEL_SETUP_REVERT_S * 1000));
    if (panel_config_revert_boot(false) > 0) {
        char why[64];
        snprintf(why, sizeof(why), "the broker was not reached within %d s", PANEL_SETUP_REVERT_S);
        revert(why);
    }
    vTaskDelete(NULL);
}

void panel_setup_mqtt_boot(void)
{
    int boots = panel_config_revert_boot(true);
    if (boots <= 0) {
        return;
    }
    if (boots > PANEL_SETUP_REVERT_BOOTS) {
        char why[64];
        snprintf(why, sizeof(why), "%d boots without reaching the broker", boots - 1);
        revert(why);
        return;
    }
    ESP_LOGW(TAG, "configuration from MQTT on trial (boot %d of %d): it is put back unless the broker is "
                  "reached within %d s", boots, PANEL_SETUP_REVERT_BOOTS, PANEL_SETUP_REVERT_S);
    if (xTaskCreate(revert_task, "setup_revert", 4096, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no room for the revert timer - only the boot count guards this configuration");
    }
}

void panel_setup_mqtt_connected(void)
{
    char note[96];
    if (panel_config_revert_said(note, sizeof(note))) {
        char out[160];
        snprintf(out, sizeof(out), "{\"t\":\"setup\",\"reverted\":true,\"note\":\"%s\"}", note);
        say(out);
    }
    if (panel_config_revert_boot(false) > 0) {
        panel_config_revert_arm(false);
        panel_config_t c;
        bool stored = panel_config_load(&c) == ESP_OK;
        plain(c.id);
        char out[128];
        snprintf(out, sizeof(out), "{\"t\":\"setup\",\"confirmed\":true,\"id\":\"%s\"}", stored ? c.id : "");
        say(out);
        ESP_LOGI(TAG, "configuration from MQTT confirmed: the broker is reachable on it");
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
    if (!s.line && !(vn == 7 && !memcmp(verb, "restore", 7))) {
        refuse("not a setup verb", "dn/setup/line carries a setup line, dn/setup/restore puts the "
                                   "previous configuration back.");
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
    } else if (may_run()) {
        /* Does not return when it stores: it restarts into the configuration. */
        panel_setup_remote(s.line ? s.text : "restore", say);
    }
    return true;
}

#else /* not a PANEL_MQTT_OTA image: none of the above is linked */

void panel_setup_mqtt_boot(void) {}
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
