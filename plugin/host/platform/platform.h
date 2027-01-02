#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * What a scenario may say to the OS's platform bindings.
 *
 * The same four properties plugin/host/fakes/ is under, applied one level
 * down. A capability double stands between a *plugin* and the device; these
 * stand between the *operating system* - panel/main/ - and the device, which
 * is the boundary #26 needed answered to boot the product on a host.
 *
 *   scriptable       a scenario says what a call returns before it happens
 *   recording        what did the OS pass, and how many times
 *   fault-injecting  refuse, time out, return the wrong thing
 *   faithful         checked, not claimed: every double carries an @mirrors
 *                    block naming the IDF file it copied and listing the
 *                    refusals one by one, and plugin/test/test_boundaries.py
 *                    fails one whose surface drifts from
 *                    plugin/host/platform/bindings.json in either direction.
 *
 * Refusal is the default and it is the point. An outcome no scenario scripted
 * - a scan, a join, a manifest, a time sync - is a refusal here, so the paths
 * nobody writes a test for are the ones running unless a test says otherwise.
 * Configuration calls (esp_wifi_init, esp_netif_init, uart_driver_install)
 * are accepted and recorded rather than refused, because they report the
 * absence of hardware by aborting on a device rather than by returning
 * something a caller routes around, and a double that refused them would test
 * ESP_ERROR_CHECK rather than the OS. Each one has a fault injector so the
 * refusal is still reachable.
 *
 * Everything here is named `fake_*` and none of it is part of any binding's
 * surface - the same rule, and the same test, as plugin/host/fakes/fakes.h.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Put every platform double back to refusing. Each reset is weak in
 * plugin/host/platform/fake_platform_reset.c, so an OS build that links some
 * of these and not others still links. */
void fake_platform_reset_all(void);

/* --------------------------------------------------------------- nvs_flash */

/* Empties the store: a fresh part, never written. */
void fake_nvs_reset(void);

/* Keeps the store and drops every open handle, which is what a restart does
 * to a device and what a scenario means by "and then it rebooted". The
 * distinction between this and fake_nvs_reset() is the whole of what NVS is
 * for, so the double has to be able to tell them apart. */
void fake_nvs_restart(void);

/* What nvs_flash_init() answers until an erase, or for good when
 * `erase_clears` is false (panel_config.c's panel_nvs_start() erases on two). */
void fake_nvs_flash_fail(esp_err_t answer, bool erase_clears);

/* Write a value into the store from outside the OS, which is how a scenario
 * says "this board has been provisioned" without going through the code that
 * provisions it. */
void fake_nvs_put_str(const char *ns, const char *key, const char *value);
void fake_nvs_put_i32(const char *ns, const char *key, int32_t value);
void fake_nvs_put_u8(const char *ns, const char *key, uint8_t value);

/* Read one back, or NULL. `fake_nvs_erased()` counts the whole-namespace
 * erases, because "written whole" is a property panel_config.c and the probe
 * agreed on and a partial write is the failure it exists to prevent. */
const char *fake_nvs_get_str(const char *ns, const char *key);
bool        fake_nvs_has(const char *ns, const char *key);
int         fake_nvs_entry_count(void);
int         fake_nvs_commit_count(void);
int         fake_nvs_erased(void);

/* Refuse the next `n` writes with ESP_ERR_NVS_NOT_ENOUGH_SPACE - a full part,
 * which is a real thing a panel meets and a branch nobody exercises. */
void fake_nvs_refuse_writes(int n);

/* Cut the power after the next `writes` writes (each set, erased key, and key of an erase-all): every later write
 * fails and lands nowhere until fake_nvs_restart() or _reset(); -1 keeps it on. Then whether it fell, a blob for a test to
 * corrupt (NULL: none), and the keys in one namespace. */
void     fake_nvs_cut_after(int writes);
bool     fake_nvs_was_cut(void);
void     fake_nvs_available(size_t entries);   /* what nvs_get_stats() says is left, 500 at first */
/* The next blob set answers ESP_OK and stores one byte flipped: a write the flash did not keep. */
void     fake_nvs_corrupt_next_blob(void);
uint8_t *fake_nvs_blob(const char *ns, const char *key, size_t *size);
int      fake_nvs_count(const char *ns);

/* ------------------------------------------- esp_wifi / esp_netif / esp_event

   The event order is the part panel/main actually depends on, so it is the
   part a scenario drives directly: STA_START, then either GOT_IP or
   DISCONNECTED with a reason. Handlers run on a task, as they do on a device,
   so the backoff delay in panel_wifi.c's disconnect handler delays that task
   and not whoever posted. */

void fake_wifi_reset(void);

/* The MAC every binding that reports one answers with. */
void fake_wifi_set_mac(const uint8_t mac[6]);

/* A scripted scan. With none of these called, esp_wifi_scan_start() answers
 * ESP_ERR_NOT_FOUND - not an empty list, which would read to the OS as "there
 * are no networks here" and is a different fact. */
void fake_wifi_add_ap(const char *ssid, int8_t rssi, bool open);
void fake_wifi_scan_fail(esp_err_t err);

/* The join. Nothing scripted means the station never associates and never
 * reports a failure either, which is a panel whose radio is on and whose
 * network is not there. */
void fake_wifi_join_succeeds(uint32_t ip_be);
void fake_wifi_join_fails(void);
/* Drop the link `ms` after it came up, so panel_wifi.c's retry ladder and
 * main.c's "this image never reached the network" branch are reachable. */
void fake_wifi_disconnect_after(int ms);

/* Recording. */
int         fake_wifi_mode(void);
const char *fake_wifi_sta_ssid(void);
const char *fake_wifi_sta_pass(void);
const char *fake_wifi_ap_ssid(void);
void        fake_wifi_no_radio(bool none);   /* a chip without Wi-Fi of its own (the P4): no station or access-point address */
int         fake_wifi_connect_count(void);
int         fake_wifi_scan_count(void);
int         fake_wifi_start_count(void);
/* Every esp_event base+id the OS registered a handler for, in order. */
int         fake_wifi_handler_count(void);

/* Fault injection on the configuration calls: the init or the start answers `err`, the next `count` joins are refused. */
void fake_wifi_init_fail(esp_err_t err);
void fake_wifi_start_fail(esp_err_t err);
void fake_wifi_refuse_connects(int count);
/* The driver was initialised and not given back. */
bool fake_wifi_holds_driver(void);

/* ------------------------------------------------------------ the portal */

void fake_httpd_reset(void);
/* Deliver a request to whichever handler the OS registered for `uri`.
 * `body` is the request body; the reply the handler wrote is readable
 * afterwards. Returns what the handler returned, or ESP_ERR_NOT_FOUND when
 * the OS registered nothing for that path. */
esp_err_t   fake_httpd_request(const char *uri, int method, const char *body);
const char *fake_httpd_reply(void);
const char *fake_httpd_reply_type(void);
bool        fake_httpd_running(void);
void        fake_httpd_fail_start(esp_err_t err);
/* Each httpd_req_recv() gives at most `bytes`, as a body split over packets does; 0 gives it whole. */
void        fake_httpd_receive_in_pieces(int bytes);

/* -------------------------------------------- esp_https_ota / esp_app_desc */

void fake_ota_reset(void);

/* What this image says it is. PLG-5 puts the set id in the version string, so
 * this is also how a scenario says which set is running. */
void fake_app_desc(const char *version, const char *project_name);

/* The manifest, as bytes, for whichever URL the OS asks for. Nothing scripted
 * means the fetch fails - a panel with no update page - rather than a 200
 * with an empty body, which would parse to nonsense. */
void fake_ota_manifest(const char *url, const char *body);
void fake_ota_manifest_status(int status);
void fake_ota_fetch_fail(void);

/* The download. `size` is what esp_https_ota_get_image_size() reports and
 * `chunk` how much each perform() adds, so the progress arithmetic - which
 * divides by a size that can be zero - runs for real. */
void fake_ota_image(int size, int chunk);
void fake_ota_download_fails_at(int bytes);
void fake_ota_finish_fails(void);
void fake_ota_begin_fails(void);

/* Probation and rollback (OTA-2, OTA-4). */
void fake_ota_set_state(int state);          /* an esp_ota_img_states_t */
int  fake_ota_state(void);
bool fake_ota_confirmed(void);

/* Recording. */
const char *fake_ota_last_url(void);
bool        fake_ota_last_verified(void);    /* was a cert bundle attached? */
int         fake_ota_fetch_count(void);
int         fake_ota_install_count(void);
int         fake_ota_abort_count(void);

/* -------------------------------------------------------------- SNTP, time */

void fake_time_reset(void);
/* Where the clock starts. Before 2020 by default, which is what a panel that
 * has never reached a time server reads, and what makes panel_time.c refuse
 * the time rather than hand out a number nobody can predict. */
void fake_time_set(int64_t unix_seconds);
void fake_time_advance(int seconds);
/* Whether a sync lands, and what it lands on. Nothing scripted means the
 * server never answers: the panel keeps the time it had. */
void fake_sntp_answers(int64_t unix_seconds);
void fake_sntp_fail(esp_err_t err);
int  fake_sntp_init_count(void);
const char *fake_sntp_server(void);

/* --------------------------------------------------- the setup console, UART */

void fake_uart_reset(void);
/* Push a line into the console panel_setup.c reads, terminator included. */
void fake_uart_feed(const char *text);
void fake_uart_install_fail(esp_err_t err);
/* The chip panel_setup.c reports to the flashing page. */
void fake_chip_model(int model);

/* ------------------------------------------------------------- esp_restart */

/* A device restart, which on a host is a fact to record rather than an action
 * to take: several paths in panel/main end in esp_restart() and a harness
 * that actually re-entered app_main() would be modelling a bootloader nobody
 * asked it to model. The call marks the OS as having asked and unwinds the
 * calling task, so the code after it does not run - which is the property
 * every caller was written against. */
int         fake_restart_count(void);
/* Called by esp_restart() before it ends the task: the Android app asks Java to restart the process. @req APP-11 */
void        fake_restart_on(void (*hook)(void));
const char *fake_restart_reason(void);
