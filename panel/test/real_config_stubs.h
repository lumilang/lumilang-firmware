#pragma once
/* @req HW-1. What panel_setup.c and screen_confirm.c link against beyond the panel's own sources, for a host test that runs the real
 * panel_config.c: test_update_keeps_config.c and test_board_unset.c. */
#include <setjmp.h>

#include "crash_report.h"

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type) { (void) type; memset(mac, 0xAB, 6); return ESP_OK; }
static int s_restarts, s_wakes;
static bool s_unconfirmed;
static const char *s_firmware = "0.1.3+new";
void esp_restart(void) { s_restarts++; }
void panel_restart_planned(void) { s_restarts++; }
void panel_restart_now(void) { s_restarts++; }
void panel_confirm_command(char *args) { (void) args; }
void panel_trial_guard_start(int seconds) { (void) seconds; }
void panel_trial_guard_stop(void) {}
static esp_reset_reason_t s_reset_reason = ESP_RST_POWERON;
esp_reset_reason_t esp_reset_reason(void) { return s_reset_reason; }
void panel_wdog_start(void) {}
void panel_boot_guard_start(void) {}
void panel_boot_guard_stop(void) {}
static jmp_buf s_restarted;   /* crash_report_restart() does not return: a test that expects it waits here */
void crash_report_restart(const char *cause) { (void) cause; s_restarts++; longjmp(s_restarted, 1); }
void panel_confirm_wake(void) { s_wakes++; }
void panel_confirm_restart(void) { s_restarts++; }
void panel_setup_mqtt_connected(void) {}
const char *panel_confirm_firmware(void) { return s_firmware; }
bool panel_ota_unconfirmed(void) { return s_unconfirmed; }
void panel_ota_confirm(void) {}
bool panel_ota_source_named(const char *name, update_source_t *source)
{
    static const char *const NAMES[] = {"lumilang", "server", "off"};
    for (int index = 0; name && index < 3; index++) {
        if (!strcmp(name, NAMES[index])) {
            *source = (update_source_t) index;
            return true;
        }
    }
    return false;
}
void panel_ota_source_set(update_source_t source) { (void) source; }
const char *panel_ota_source_name(void) { return "lumilang"; }
void panel_ota_confirm_by_hand(char *reply, size_t size) { (void) reply; (void) size; }
void panel_confirm_random(uint8_t *out, size_t size) { memset(out, 7, size); }
#include "store_stubs.h"
esp_err_t panel_wifi_provision(const char *ssid, const char *pass) { (void) ssid; (void) pass; return ESP_OK; }
static bool s_network_stored;
bool panel_wifi_have_creds(void) { return s_network_stored; }   // namecheck: ok the name panel_setup.c links against
esp_err_t panel_wifi_store(const char *ssid, const char *pass) { (void) ssid; (void) pass; s_network_stored = true; return ESP_OK; }
void panel_wifi_forget(void) { s_network_stored = false; }
bool panel_wifi_scan_start(void) { return false; }
bool panel_wifi_scan_busy(void) { return false; }
int panel_wifi_scan_take(panel_wifi_ap_t **rows) { *rows = NULL; return 0; }

#include "tab5_line.h"

static int fails;
#define CHECK(condition, what) do { if (!(condition)) { printf("  FAIL  %s\n", what); fails++; } else { printf("  ok    %s\n", what); } } while (0)
