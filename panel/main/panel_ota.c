/* @req HW-1
 * @req OTA-1
 * @req OTA-3
 * @req OTA-5
 * @req HW-21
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
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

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

/* When the manifest was last actually fetched - successfully or not. -1 means
 * never this boot, which is honest on a board that has not reached Wi-Fi yet:
 * watch_task() only starts once the network first comes up. The uptime field
 * a few files over (ui_settings.c) already computes an elapsed time fresh on
 * every read from esp_timer_get_time() rather than keeping a running clock;
 * this is the same idea applied to "when did we last ask", because that is
 * what this state actually is - a repeating action that either has run at
 * least once or has not, with every run (found something or not, reached the
 * page or not) updating the same one answer. */
static int64_t s_last_check_us = -1;

static void note_checked(void)
{
    s_last_check_us = esp_timer_get_time();
}

static void manifest_url(char *out, size_t n);

/* The hold. @req OTA-5
 *
 * Once the version carries the build, a hand-built image always differs from
 * the store's, and the watch below would replace it a minute after it reached
 * Wi-Fi - which is what made two days of board reports untrustworthy. So a
 * `.dev` build holds: the watch keeps fetching and keeps logging, and does not
 * install. Resolved from the running version on first use rather than at
 * watch start, so FOLLOW can answer before the network is up; kept in RAM
 * only, so a reboot returns to the rule. */
static int s_hold = -1;             /* -1: not yet read off the version */
static bool s_hold_said;

static bool held(void)
{
    if (s_hold < 0) {
        s_hold = store_url_dev_build(panel_ota_running_version()) ? 1 : 0;
    }
    return s_hold == 1;
}

/* True, and said once, when a differing `published` version is not to be
 * installed over this image. */
static bool holding(const char *published)
{
    if (!held()) {
        return false;
    }
    if (!s_hold_said) {
        s_hold_said = true;
        ESP_LOGW(TAG, "holding: the channel publishes %s and this image is %s "
                      "(%s) - not installing it. FOLLOW RELEASE on the control "
                      "channel lets it through until the next boot",
                 published, panel_ota_running_version(),
                 store_url_dev_build(panel_ota_running_version())
                     ? "a hand build, .dev" : "held from the console");
    }
    return true;
}

bool panel_ota_held(void)
{
    return held();
}

void panel_ota_hold(bool hold)
{
    s_hold = hold ? 1 : 0;
    s_hold_said = false;
    if (hold) {
        ESP_LOGW(TAG, "holding: %s will not be replaced by the channel until "
                      "FOLLOW RELEASE or a reboot", panel_ota_running_version());
    } else {
        ESP_LOGW(TAG, "released: %s follows the channel again until a reboot",
                 panel_ota_running_version());
    }
}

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

/* Who owns the update partition right now. @req DEV-14
 *
 * PROD-BLOCKER — the other holder of this flag is DEV-14's binary push, on
 * images built with PANEL_MQTT_OTA and on boards that publish approved in
 * their up/health. Neither gate is here: this pair is about two writers of
 * one partition, and it would be needed even if every board were approved.
 *
 * s_running was a flag this file set and read on its own tasks, and reading
 * it through panel_ota_in_progress() before starting something else is a
 * check with a gap in the middle: the watch task's own `if (s_running)` runs
 * a minute after whatever asked. Once a second writer of the same OTA
 * partition exists - a firmware push arriving over MQTT - that gap is two
 * writers interleaved into one partition, which esp_ota_write() cannot
 * detect and the SHA-256 at the end would only notice after a megabyte.
 *
 * So the flag gets a test-and-set, and this pair is the only way to take it
 * or give it back. Not only for callers outside this file: the writers in
 * here race each other too, and did before DEV-14 existed. watch_task() is
 * its own task, panel_ota_start() is called from the UI task (ui_clock.c,
 * ui_settings.c) and from the MQTT subscriber (panel_mqtt_log.c), so an
 * `if (s_running)` followed a few lines later by `s_running = true` is the
 * same gap this pair was introduced to close - a spinlock held on one side
 * of a race is not a fix. Every writer below therefore goes through
 * panel_ota_claim() / panel_ota_release(); s_running is written nowhere else.
 *
 * The one rule that comes with that: a successful claim must be released on
 * every path out, including the ones that fail early, or the partition stays
 * taken for the rest of the boot and no update runs again.
 *
 * A spinlock rather than a mutex because the critical section is two
 * instructions and one of the callers is esp-mqtt's event task, which must
 * not block. */
static portMUX_TYPE s_claim = portMUX_INITIALIZER_UNLOCKED;

bool panel_ota_claim(void)
{
    bool mine = false;
    portENTER_CRITICAL(&s_claim);
    if (!s_running) {
        s_running = true;
        mine = true;
    }
    portEXIT_CRITICAL(&s_claim);
    return mine;
}

void panel_ota_release(void)
{
    portENTER_CRITICAL(&s_claim);
    s_running = false;
    portEXIT_CRITICAL(&s_claim);
}

int64_t panel_ota_seconds_since_check(void)
{
    if (s_last_check_us < 0) {
        return -1;
    }
    return (esp_timer_get_time() - s_last_check_us) / 1000000;
}

/* Is the image now running the one the bootloader is still holding a rollback
 * over? @req OTA-4 @req OTA-6
 *
 * Exactly the state panel_ota_confirm() below cancels, asked rather than
 * acted on, because it is no longer only this file's business. A reset while
 * this is true is not a reboot: the bootloader boots the other slot and the
 * running image is gone. That makes it a precondition of anything that
 * *causes* a reset from a distance - panel/main/ctrl_channel.c's RESTART verb
 * is the first - and a predicate written twice is a predicate that can
 * disagree with itself about whether a board is about to be rolled back.
 *
 * Anything other than ESP_OTA_IMG_PENDING_VERIFY, an error included, is
 * false. That is not leniency: the state is what the bootloader will read, so
 * a partition it cannot answer for is a partition it will not roll back
 * either, and a reset there is an ordinary reboot. */
bool panel_ota_unconfirmed(void)
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    return esp_ota_get_state_partition(p, &st) == ESP_OK
           && st == ESP_OTA_IMG_PENDING_VERIFY;
}

/* Called once the app has proved it works. Until this runs, a new image is on
 * probation and the next reset undoes it. */
void panel_ota_confirm(void)
{
    if (panel_ota_unconfirmed()) {
        ESP_LOGI(TAG, "this image works - cancelling the rollback");
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

void panel_ota_manifest_url(char *out, size_t n)
{
    manifest_url(out, n);
}

/* The "ota" namespace has a second key on a development image: DEV-14's
 * panel_ota_mqtt.c keeps "push_ok" beside this "url", the per-board approval
 * that says whether firmware may be pushed at this board over the broker.
 * One namespace for one subsystem's persistent state, so there is one place
 * to look and one to erase. That file owns it; this one only says it is
 * there. PROD-BLOCKER, @req DEV-14 */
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

/* @req HW-21 - this connection is the one that pins
 * CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN at 16,384 bytes for the whole
 * image: GitHub Pages/Fastly was measured serving full-ceiling TLS
 * records for a firmware download and ignoring a max_fragment_length
 * request outright, so the buffer cannot shrink while this call
 * reaches that origin. */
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
                /* Which chip this image was built for. A set is composed for
                 * one target (PLG-1), so the c3 and s3 builds of the same
                 * plugins are different images published on different
                 * channels - and esp_https_ota checks image format, never
                 * chip identity, so a mismatch downloads and writes
                 * successfully. The bootloader's own header check catches it
                 * only afterward, by falling back to the last-known-good slot
                 * without ever running app_main() on the bad image - which
                 * means this device never reaches panel_ota_confirm(), never
                 * logs anything of its own, and simply reboots back into what
                 * it already had. Refusing here, before anything is
                 * downloaded, is what makes that a logged refusal instead of
                 * a silent no-op forever. */
                cJSON *tgt = cJSON_GetObjectItem(j, "target");
                if (cJSON_IsString(app)
                    && !store_app_ok(app->valuestring,
                                     me ? me->project_name : NULL)) {
                    ESP_LOGW(TAG, "%s publishes '%s' and this device runs "
                                  "'%s' - not installing it. Following a "
                                  "channel does not mean becoming a different "
                                  "application.",
                             url, app->valuestring,
                             me ? me->project_name : "?");
                } else if (cJSON_IsString(tgt)
                           && !store_target_ok(tgt->valuestring,
                                               PANEL_TARGET)) {
                    ESP_LOGW(TAG, "%s publishes an image for '%s' and this "
                                  "device is '%s' - not installing it. That "
                                  "image would be downloaded, written, and "
                                  "then refused by the bootloader on the next "
                                  "boot without this device ever running it "
                                  "or saying why; refusing it here instead.",
                             url, tgt->valuestring, PANEL_TARGET ? PANEL_TARGET : "?");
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
    bool got = fetch_manifest(murl, version, sizeof(version), bin, sizeof(bin));
    note_checked();
    if (!got) {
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
    if (holding(version)) {
        if (announce_no_change) {
            report(100, "held - not installing");
        }
        return false;
    }
    install(version, bin);
    return true;
}

static void ota_task(void *arg)
{
    check(true);
    panel_ota_release();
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
        /* Wi-Fi first because it takes nothing back: the claim is what has to
         * be released again, so it is taken last and only once this pass is
         * actually going to use the partition. */
        if (!panel_wifi_is_connected() || !panel_ota_claim()) {
            continue;
        }
        char murl[256], version[48] = "", bin[320];
        manifest_url(murl, sizeof(murl));
        bool got = fetch_manifest(murl, version, sizeof(version), bin, sizeof(bin));
        note_checked();
        if (!got) {
            if (failures++ == 0) {
                ESP_LOGW(TAG, "update page unreachable - will keep trying "
                              "quietly");
            }
            panel_ota_release();
            continue;
        }
        if (failures) {
            ESP_LOGI(TAG, "update page reachable again after %d attempts",
                     failures);
            failures = 0;
        }
        if (!strcmp(version, panel_ota_running_version())
            || holding(version)) {
            panel_ota_release();
            continue;
        }
        ESP_LOGI(TAG, "a newer firmware is published (%s, running %s) - "
                      "installing it", version, panel_ota_running_version());
        report(0, "updating");
        install(version, bin);      /* reboots, or leaves the board untouched */
        panel_ota_release();
    }
}

void panel_ota_watch_start(panel_ota_cb_t progress)
{
    if (!s_cb) {
        s_cb = progress;
    }
    xTaskCreate(watch_task, "ota_watch", 8192, NULL, 3, NULL);
    ESP_LOGI(TAG, "running %s, checking for a newer one every minute%s",
             panel_ota_running_version(),
             held() ? " - holding: a hand build is not replaced by the store"
                    : "");
}

void panel_ota_start(panel_ota_cb_t progress)
{
    /* Same order as the watch: the network check first, because failing it
     * costs nothing, then the claim, which has to be given back on every path
     * that does not reach ota_task(). */
    if (!panel_wifi_is_connected()) {
        if (progress) {
            progress(0, "no network yet");
        }
        return;
    }
    if (!panel_ota_claim()) {
        return;
    }
    s_cb = progress;
    /* Its own task, and a generous stack: TLS needs several kilobytes and an
     * update that crashes the UI task is worse than no update. */
    if (xTaskCreate(ota_task, "ota", 8192, NULL, 4, NULL) != pdPASS) {
        /* Nothing will run, so nothing will release it. A claim leaked here
         * would stop every later update on this boot, including the watch. */
        ESP_LOGE(TAG, "could not start the update task");
        panel_ota_release();
        report(0, "could not start the update");
    }
}
