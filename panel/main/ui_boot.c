/* @req UI-210
 *
 * The boot screen: what the glass shows from its first lit frame until an app has a screen. Its document animates
 * from `start` against g.uptime, so a second show in one boot holds the end pose; the status line moves with the
 * panel's own milestones once a second while it is up. It gives way to the app's own view for good when boot_screen_holds()
 * says so or a tap asks for settings, so it never stands between a person and the panel. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "boot_screen.h"
#include "builtin_doc.h"
#include "esp_err.h"
#include "lumilang.h"
#include "panel.h"
#include "panel_gesture.h"
#include "plug.h"
#include "power_sleep.h"

static const char *TAG = "ui.boot";

static uint64_t s_shown;          /* lumilang_doc_id() of the boot screen's last show; 0 before the first */
static uint32_t s_start_ms;       /* now_ms() at the first show */
static const char *s_status;      /* the status last loaded, or tried: a refused one is not tried again */
static uint32_t s_serviced_ms;    /* now_ms() at the last second's look */
static bool s_network_expected;   /* read once at the first show: credentials change only on a screen that replaces this */
static bool s_network_seen;
static uint32_t s_network_up_ms;  /* now_ms() when the network was first seen up */
static bool s_kept_glass;         /* a wake from deep sleep: the glass keeps its last image until new content is drawn */

#define SETTINGS_VERB "sys.boot.settings"

/* The clock the document's g.uptime runs on: the tick main.c and panel_display.c give the renderer. */
static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static const char *status_now(void)
{
    if (panel_wifi_is_connected()) return "Finding server";
    return s_network_expected ? "Joining Wi-Fi" : "Starting";
}

static bool holds(void)
{
    uint32_t now = now_ms();
    bool network_up = panel_wifi_is_connected();
    if (network_up && !s_network_seen) {
        s_network_seen = true;
        s_network_up_ms = now;
    }
    return boot_screen_holds(s_network_expected, now - s_start_ms, network_up, now - s_network_up_ms);
}

/* The app says from here on why it has nothing to show; with none open, the home app does. @req UI-213 */
void ui_boot_end(void)
{
    if (plug_boot_ended()) return;
    ESP_LOGI(TAG, "the boot screen gives way after %" PRIu32 " ms", s_shown ? now_ms() - s_start_ms : 0);
    plug_boot_end();
    if (plug_active()) plug_refresh(NULL);
    else panel_home();
}

/* The state for `status`: the document reads all four keys. */
static void state_write(char *state, size_t room, const char *status)
{
    char version[72];
    lumilang_json_escape(version, sizeof version, panel_ota_running_version());
    snprintf(state, room, "{\"status\":\"%s\",\"version\":\"%s\",\"still\":%d,\"start\":%" PRIu32 "}", status, version,
             panel_display_is_epd(), s_start_ms);
}

bool ui_boot_up(void)
{
    return s_shown && s_shown == lumilang_doc_id();
}

/* The document inflated and loaded with `status`: a local one takes no patch, so a new status loads it again. */
static esp_err_t load(const char *status)
{
    char *text = builtin_doc("boot");
    s_status = status;
    if (!text) return ESP_ERR_NO_MEM;
    char state[192];
    state_write(state, sizeof state, status);
    lumilang_report_t report;
    esp_err_t result = lumilang_load_local(text, state, &report);
    free(text);   /* lumilang reads a document's text only while it parses it */
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "the boot screen did not render (%s) at line %d", esp_err_to_name(result), report.err_line);
        return result;
    }
    s_shown = lumilang_doc_id();
    return ESP_OK;
}

void ui_boot_service(void)
{
    if (plug_boot_ended() || !ui_boot_up() || now_ms() - s_serviced_ms < 1000) return;
    s_serviced_ms = now_ms();
    if (!holds()) {
        ui_boot_end();
        return;
    }
    const char *status = status_now();
    if (strcmp(status, s_status) && panel_updating()) load(status);
}

esp_err_t ui_boot_show(void)
{
    if (ui_boot_up() || s_kept_glass || plug_boot_ended()) return ESP_OK;
    if (!s_shown && !boot_screen_on_start(power_boot_wake())) {
        s_kept_glass = true;
        return ESP_OK;
    }
    if (!s_shown) {
        s_start_ms = now_ms();
#if PANEL_SIM
        s_network_expected = true;   /* the bench's network is a wire and needs no credentials */
#else
        s_network_expected = panel_wifi_have_creds();
#endif
    }
    if (!holds()) {
        plug_boot_end();   /* before any app has drawn: the first one opens with its own view */
        return ESP_OK;
    }
    return load(s_shown ? status_now() : "Starting");
}

bool ui_boot_event(const char *verb)
{
    if (!verb || strcmp(verb, SETTINGS_VERB)) return false;
    ui_boot_end();
    panel_gesture_verb("sys.settings");
    return true;
}
