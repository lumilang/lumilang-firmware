/* @req HW-1
 * @req OTA-1
 * @req OTA-3
 *
 * Pulling firmware from a web page.
 *
 * There is no update server here and no broker. A GitHub Pages site is a
 * directory of static files behind a CDN with a valid certificate, which is
 * everything an update actually needs: somewhere to put a binary, and a way
 * for a device to be sure it came from you. Nothing has to be running for a
 * panel to update, and nothing has to be paid for.
 *
 * The manifest exists so the panel can decide whether to bother. Downloading
 * two megabytes to discover it is the same two megabytes is rude on a shared
 * network and slow on a bad one.
 *
 *   firmware.json   {"version": "abc1234", "url": "panel.bin", "notes": "..."}
 *
 * `url` is resolved against the manifest's own location, so moving the whole
 * site does not mean editing the manifest.
 *
 * Rollback is the part that makes this safe to do to a panel on a wall. The
 * bootloader marks a freshly written slot pending-verify; if the new firmware
 * does not reach panel_ota_confirm() the next boot goes back to the slot that
 * worked. A bad update costs a reboot, not a trip with a USB cable.
 */
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "panel.h"
#include "store_url.h"

static const char *TAG = "ota";

/* Where to look. Overridable in NVS so a fork does not need a rebuild, and so
 * a panel can be pointed at a staging page without one either.
 *
 * The path segment before firmware/ is the site slug from tools/mksite.py: the
 * whole site sits behind an unguessable directory rather than at the root. It
 * keeps the feed off crawlers, and that is all it does - the slug ships inside
 * every binary, so anyone holding an image holds the path. Confidentiality of
 * the feed is not what protects a panel; signing is, and that is OTA-2. */
#define DEFAULT_MANIFEST \
    "https://OWNER.github.io/lumilang/cvsfl/firmware/firmware.json"

static volatile bool s_running;
static panel_ota_cb_t s_cb;

static void manifest_url(char *out, size_t n);

static void report(int pct, const char *state)
{
    ESP_LOGI(TAG, "%s (%d%%)", state, pct);
    if (s_cb) {
        s_cb(pct, state);
    }
}

const char *panel_ota_running_version(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    return d ? d->version : "?";
}

bool panel_ota_in_progress(void) { return s_running; }

/* Called once the app has proved it works. Until this runs, a new image is on
 * probation and the next reset undoes it. */
void panel_ota_confirm(void)
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(p, &st) == ESP_OK
        && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "this image works - cancelling the rollback");
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

void panel_ota_manifest_url(char *out, size_t n)
{
    manifest_url(out, n);
}

static void manifest_url(char *out, size_t n)
{
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READONLY, &h) == ESP_OK) {
        size_t len = n;
        if (nvs_get_str(h, "url", out, &len) == ESP_OK && out[0]) {
            nvs_close(h);
            return;
        }
        nvs_close(h);
    }
    strlcpy(out, DEFAULT_MANIFEST, n);
}

/* Resolves a possibly relative `url` against the manifest it came from. */
static void resolve(const char *base, const char *url, char *out, size_t n)
{
    if (!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8)) {
        strlcpy(out, url, n);
        return;
    }
    const char *slash = strrchr(base, '/');
    size_t keep = slash ? (size_t) (slash - base + 1) : strlen(base);
    if (keep >= n) {
        keep = n - 1;
    }
    memcpy(out, base, keep);
    out[keep] = 0;
    strlcat(out, url, n);
}

static bool fetch_manifest(const char *url, char *version, size_t vn,
                           char *bin, size_t bn)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return false;
    }
    bool ok = false;
    char body[512] = "";
    if (esp_http_client_open(c, 0) == ESP_OK) {
        esp_http_client_fetch_headers(c);
        int got = esp_http_client_read(c, body, sizeof(body) - 1);
        int status = esp_http_client_get_status_code(c);
        if (got > 0 && status == 200) {
            body[got] = 0;
            cJSON *j = cJSON_Parse(body);
            if (j) {
                cJSON *v = cJSON_GetObjectItem(j, "version");
                cJSON *u = cJSON_GetObjectItem(j, "url");
                /* Which application this image is. The store publishes a
                 * channel per composed set, all of them one directory apart in
                 * one catalogue, so "followed the wrong channel" is a mistake
                 * a person can now make - and its cost would be a panel
                 * running a different program that boots, marks itself valid
                 * and is not what anybody meant by installing a plugin. A
                 * manifest that names no application is accepted: that is
                 * every manifest published before this field existed. */
                cJSON *app = cJSON_GetObjectItem(j, "app");
                const esp_app_desc_t *me = esp_app_get_description();
                if (cJSON_IsString(app)
                    && !store_app_ok(app->valuestring,
                                     me ? me->project_name : NULL)) {
                    ESP_LOGW(TAG, "%s publishes '%s' and this device runs "
                                  "'%s' - not installing it. Following a "
                                  "channel does not mean becoming a different "
                                  "application.",
                             url, app->valuestring,
                             me ? me->project_name : "?");
                } else if (cJSON_IsString(v) && cJSON_IsString(u)) {
                    strlcpy(version, v->valuestring, vn);
                    resolve(url, u->valuestring, bin, bn);
                    ok = true;
                }
                cJSON_Delete(j);
            }
        } else {
            ESP_LOGW(TAG, "manifest returned %d", status);
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return ok;
}

/* Downloads and installs the image the manifest names. Everything before this
 * point is deciding whether to; from here on the only outcomes are a reboot
 * into the new firmware or an untouched board. */
static void install(const char *version, const char *bin)
{
    ESP_LOGI(TAG, "%s -> %s from %s", panel_ota_running_version(), version, bin);

    esp_http_client_config_t http = {
        .url = bin,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t cfg = {.http_config = &http};
    esp_https_ota_handle_t h = NULL;
    if (esp_https_ota_begin(&cfg, &h) != ESP_OK) {
        report(0, "download refused");
        return;
    }
    int total = esp_https_ota_get_image_size(h), last = -1;
    esp_err_t err;
    while ((err = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int done = esp_https_ota_get_image_len_read(h);
        int pct = total > 0 ? (done * 100) / total : 0;
        if (pct != last && pct % 5 == 0) {
            last = pct;
            report(pct, "downloading");
        }
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        report(0, "download did not finish - nothing was changed");
        return;
    }
    if (esp_https_ota_finish(h) != ESP_OK) {
        report(0, "image rejected");
        return;
    }
    report(100, "installed - restarting");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

/* One check. Returns true when an update was found and started. */
static bool check(bool announce_no_change)
{
    char murl[256], version[48] = "", bin[320];
    manifest_url(murl, sizeof(murl));

    if (announce_no_change) {
        report(0, "checking");
    }
    if (!fetch_manifest(murl, version, sizeof(version), bin, sizeof(bin))) {
        if (announce_no_change) {
            report(0, "could not reach the update page");
        }
        return false;
    }
    if (!strcmp(version, panel_ota_running_version())) {
        if (announce_no_change) {
            report(100, "already up to date");
        }
        return false;
    }
    install(version, bin);
    return true;
}

static void ota_task(void *arg)
{
    check(true);
    s_running = false;
    vTaskDelete(NULL);
}

/* --------------------------------------------------------------- the watch
 *
 * A panel on a wall is not somewhere anyone goes to press a button, so it
 * checks by itself: the manifest once a minute, and if the version is not the
 * one running, it updates. Nobody is asked, because there is nobody there.
 *
 * That is only defensible because of what is underneath it. The image is
 * fetched over TLS against the certificate bundle, so a version string alone
 * cannot redirect a panel to someone else's binary; and a new image is on
 * probation until it has drawn the screen, so an update that does not work
 * undoes itself on the next boot. Take either of those away and automatic
 * updates become a way to brick a wall of panels at once - see OTA-2, which
 * says what is still missing.
 *
 * A minute is cheap: the manifest is under 200 bytes and the check costs one
 * TLS handshake. A failing network is not punished for it either - failures
 * are counted and logged on the way in and on the way out, rather than once
 * a minute forever.
 */
static void watch_task(void *arg)
{
    int failures = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(60000));
        if (s_running || !panel_wifi_is_connected()) {
            continue;
        }
        s_running = true;
        char murl[256], version[48] = "", bin[320];
        manifest_url(murl, sizeof(murl));
        if (!fetch_manifest(murl, version, sizeof(version), bin, sizeof(bin))) {
            if (failures++ == 0) {
                ESP_LOGW(TAG, "update page unreachable - will keep trying "
                              "quietly");
            }
            s_running = false;
            continue;
        }
        if (failures) {
            ESP_LOGI(TAG, "update page reachable again after %d attempts",
                     failures);
            failures = 0;
        }
        if (!strcmp(version, panel_ota_running_version())) {
            s_running = false;
            continue;
        }
        ESP_LOGI(TAG, "a newer firmware is published (%s, running %s) - "
                      "installing it", version, panel_ota_running_version());
        report(0, "updating");
        install(version, bin);      /* reboots, or leaves the board untouched */
        s_running = false;
    }
}

void panel_ota_watch_start(panel_ota_cb_t progress)
{
    if (!s_cb) {
        s_cb = progress;
    }
    xTaskCreate(watch_task, "ota_watch", 8192, NULL, 3, NULL);
    ESP_LOGI(TAG, "running %s, checking for a newer one every minute",
             panel_ota_running_version());
}

void panel_ota_start(panel_ota_cb_t progress)
{
    if (s_running) {
        return;
    }
    if (!panel_wifi_is_connected()) {
        if (progress) {
            progress(0, "no network yet");
        }
        return;
    }
    s_cb = progress;
    s_running = true;
    /* Its own task, and a generous stack: TLS needs several kilobytes and an
     * update that crashes the UI task is worse than no update. */
    xTaskCreate(ota_task, "ota", 8192, NULL, 4, NULL);
}
