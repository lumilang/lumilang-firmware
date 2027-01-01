/* @req HW-1
 * @req OTA-1
 * @req OTA-2
 * @req OTA-3
 * @req OTA-5
 * @req HW-21
 * @req OTA-11
 * @req OTA-4
 * @req OTA-17
 * @req PWR-5
 * @req OTA-18
 * @req OTA-23
 * @req OTA-24
 *
 * Pulling firmware from a static page: firmware.json names a version and a
 * url resolved against the manifest's own location, so the panel downloads
 * only a version it is not running. A new slot is on probation until
 * panel_ota_confirm(); otherwise the next boot returns to the one that worked.
 */
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "plug.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"
#ifdef CONFIG_SECURE_SIGNED_ON_UPDATE
#include "esp_secure_boot.h"
#endif

#include "ota_manifest.h"
#include "ota_probation.h"
#include "ota_rhythm.h"
#include "ota_screen.h"
#include "panel.h"
#include "panel_outputs_esp.h"
#include "panel_wdog.h"
#include "power_sleep.h"
#include "screen_confirm.h"   /* panel_nvs_text_get/set */
#include "store_url.h"
#include "tls_dates.h"
#ifdef ESP_PLATFORM
#include "chainload.h"   /* chain_kept_floor(): the one read of NVS ota/floor, the loader's too */
#include "plug_verify.h"
#include "lwip/netdb.h"
#endif

static const char *TAG = "ota";

/* Where to look: the firmware site of the build setting PANEL_FIRMWARE_ORIGIN (store_url.h). Overridable in NVS
 * so a panel can be pointed at a staging page without a rebuild.
 *
 * The path segment before firmware/ is the site slug from tools/mksite.py: the
 * whole site sits behind an unguessable directory rather than at the root. It
 * keeps the feed off crawlers, and that is all it does - the slug ships inside
 * every binary, so anyone holding an image holds the path. Confidentiality of
 * the feed is not what protects a panel; signing is, and that is OTA-2. */
#define DEFAULT_MANIFEST PANEL_FW_ORIGIN "firmware/firmware.json"

static volatile bool s_running;
static panel_ota_cb_t s_cb;
static char *s_offer;   /* a server's manifest url for the next person's check, taken once (OTA-24) */
static char *s_offered;   /* the url the running pass follows, NULL for the store's */
static volatile bool s_managed;   /* a server said it manages this panel: no store check this boot (OTA-24) */
static bool s_watch;                /* the watch runs, and runs a manual check too */
static void watch_kick(void);
static volatile bool s_person_check, s_wake_check, s_check_now, s_forget_etag;   /* set before s_watch is notified */

/* Measured use 5,476 B at most in QEMU; kept at 8 KB because mbedTLS depth varies by chain, PSRAM and IDF. */
#define OTA_STACK 8192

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
static bool s_hold_asked;           /* FOLLOW HOLD: the unattended checks wait too, not only the install */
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
    s_hold_asked = hold;
    s_hold_said = false;
    if (!hold) s_forget_etag = true;   /* a 304 would repeat the held verdict */
    if (hold) {
        ESP_LOGW(TAG, "holding: %s will not be replaced by the channel until "
                      "FOLLOW RELEASE or a reboot", panel_ota_running_version());
    } else {
        ESP_LOGW(TAG, "released: %s follows the channel again until a reboot",
                 panel_ota_running_version());
    }
}

static volatile uint32_t s_progress;

uint32_t panel_ota_progress_count(void) { return s_progress; }

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. A switch is asked on any task and made on the OTA task, which has the stack for TLS. */
static volatile int s_channel_ask = -1;      /* the store_channel_t asked for, -1 when none */
static volatile bool s_channel_unpin;        /* the asked switch also erases the pinned address once it is made */
static const char *s_channel_note = "";      /* what the last switch came to; always a literal */
static volatile uint32_t s_channel_serial;   /* moves when the note or the channel does, so an open sheet redraws */
#endif

/* How the last check ended, for the settings sheet: always a literal, "" before the first; `s_again` when the cause can
 * pass by itself, so the next hourly check may well succeed. @req OTA-3 */
static const char *s_outcome = "";
static bool s_again;
static const char UNREACHED[] = "could not reach the update page";
static const char *s_why = UNREACHED;   /* why the last manifest gave no image: UNREACHED until it is asked */

static void outcome(const char *words, bool again)
{
    s_outcome = words;
    s_again = again;
}

const char *panel_ota_outcome(bool *again)
{
    *again = s_again && panel_ota_source() == UPDATE_SOURCE_SITE && !s_managed && !s_hold_asked;   /* else no check comes by itself */
    return s_outcome;
}

static void report(int pct, const char *state)
{
    outcome(state, false);
    ESP_LOGI(TAG, "%s (%d%%)", state, pct);
    s_progress++;
    if (!power_sleeper()) ota_screen_progress(pct);   /* @req PWR-5: a sleeper draws no percent frames */
    if (s_cb) {
        s_cb(pct, state);
    }
}

/* The version last refused, so the watch does not download it again at every check; kept in NVS, because a sleeper
 * boots at every wake and RAM would forget it. @req OTA-4 */
static char s_refused[sizeof(((esp_app_desc_t *) 0)->version)];
static const char *s_refused_why = "an earlier try failed, waiting for a newer version";   /* until refuse() says it this boot */
static char s_rolled_back[sizeof(s_refused)];
enum { ROLLBACK_UNSAID, ROLLBACK_DEADLINE, ROLLBACK_CRASH_LOOP };   /* ota/rbwhy: the index into ROLLBACK_REASONS */
static const char *const ROLLBACK_REASONS[] = {"", "not confirmed in time", "crash loop"};
static uint8_t s_rolled_back_why;
static bool s_crash_loop;
#define OTA_SPACE "ota"

static void refusal_save(const char *version)
{
    panel_nvs_text_set(OTA_SPACE, "refused", version);
}

static void refusal_load(void)
{
    if (!panel_nvs_text_get(OTA_SPACE, "refused", s_refused, sizeof s_refused)) s_refused[0] = 0;
}

/* @req OTA-3. Where updates come from: NVS ota/src, read once; absent is the firmware site. */
static const char *const SOURCE_NAME[UPDATE_SOURCE_COUNT] = {"lumilang", "server", "off"};
static int s_source = -1;

bool panel_ota_source_named(const char *name, update_source_t *source)
{
    for (int index = 0; name && index < UPDATE_SOURCE_COUNT; index++) {
        if (!strcmp(name, SOURCE_NAME[index])) {
            *source = (update_source_t) index;
            return true;
        }
    }
    return false;
}

update_source_t panel_ota_source(void)
{
    if (s_source < 0) {
        char name[10] = "";
        update_source_t source = UPDATE_SOURCE_SITE;
        panel_nvs_text_get(OTA_SPACE, "src", name, sizeof name);
        panel_ota_source_named(name, &source);
        s_source = source;
    }
    return (update_source_t) s_source;
}

const char *panel_ota_source_name(void) { return SOURCE_NAME[panel_ota_source()]; }

void panel_ota_source_set(update_source_t source)
{
    s_source = source;
    panel_nvs_text_set(OTA_SPACE, "src", SOURCE_NAME[source]);
    panel_ota_channel_changed();
}

bool panel_ota_managed(void) { return s_managed; }

static const char FROM_SERVER[] = "updates come from this panel's server";

static bool from_server(void) { return s_managed || panel_ota_source() == UPDATE_SOURCE_SERVER; }

/* True once `version` has had OTA_TRIES_MAX tries; cleared when an image confirms. With `count`, this install is one: once
 * its image is whole and about to boot, so a power cut from there, rollback included, has cost one. @req OTA-23 */
static bool tries_spent(const char *version, bool count)
{
    nvs_handle_t handle;
    char tried[sizeof s_refused] = "";
    uint8_t stored = 0;
    if (power_flash_blocked() || nvs_open(OTA_SPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
    size_t length = sizeof tried;
    if (nvs_get_str(handle, "tried", tried, &length) == ESP_OK) nvs_get_u8(handle, "tries", &stored);
    uint8_t after = ota_tries_after(tried, stored, version);
    if (count) {
        nvs_set_str(handle, "tried", version);
        nvs_set_u8(handle, "tries", after);
        nvs_erase_key(handle, "rbwhy");   /* else a bootloader rollback of this install reports an earlier one's reason */
        nvs_commit(handle);
    }
    nvs_close(handle);
    return ota_tries_spent(after);
}

/* The build number this image carries, and the highest one an image confirmed on this panel carried. @req OTA-2 */
static uint32_t running_build_number(void)
{
    const esp_app_desc_t *described = esp_app_get_description();
    return described ? described->secure_version : 0;
}

/* The kept floor up to this image's number, in the caller's open handle; the caller commits. */
static void floor_raise(nvs_handle_t handle)
{
    int32_t kept = 0;
    uint32_t number = running_build_number();
    nvs_get_i32(handle, "floor", &kept);
    if (number > (uint32_t) kept && nvs_set_i32(handle, "floor", (int32_t) number) == ESP_OK) {
        ESP_LOGI(TAG, "build floor raised to %" PRIu32 ": an update built before it is refused", number);
    }
}

void panel_ota_floor_raise(void)
{
    nvs_handle_t handle;
    if (power_flash_blocked() || nvs_open(OTA_SPACE, NVS_READWRITE, &handle) != ESP_OK) return;
    floor_raise(handle);
    nvs_commit(handle);
    nvs_close(handle);
}

static const char *refuse(const char *version, const char *why)
{
    strlcpy(s_refused, version, sizeof(s_refused));
    refusal_save(version);
    s_refused_why = why;
    ESP_LOGW(TAG, "%s refused: %s - the running image and boot slot are untouched",
             version, why);
    report(0, why);
    return why;
}

/* @req OTA-2 - the first 8 bytes of the digest IDF checks updates against, as hex. */
const char *panel_ota_key(void)
{
#ifdef CONFIG_SECURE_SIGNED_ON_UPDATE
    static char key[17];
    esp_image_sig_public_key_digests_t d;
    if (!key[0] && esp_secure_boot_get_signature_blocks_for_running_app(true, &d) == ESP_OK) {
        for (int i = 0; i < 8; i++) {
            snprintf(key + 2 * i, 3, "%02x", d.key_digests[0][i]);
        }
    }
    return key[0] ? key : NULL;
#else
    return NULL;
#endif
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
 * its own task, panel_ota_start() is called from the UI task (ui_settings.c)
 * and from the MQTT subscriber (panel_mqtt_log.c), so an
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

#if PANEL_OTA_RECEIVE
static RTC_NOINIT_ATTR ota_receive_t s_receive;   /* kept across a software restart, random at power-on */

bool panel_ota_receive_only(void)
{
    static int8_t only = -1;   /* app_main asks first, before a second task can */
    if (only < 0) only = ota_receive_boot(&s_receive);
    return only;
}

/* Never on probation (that reset rolls the image back); the next boot hears no broker word, so the record carries it (OTA-3). */
static void receive_restart(const char *version, const char *why, const char *offer)
{
    if (panel_ota_receive_only() || panel_ota_unconfirmed() || power_sleeper() || !ota_receive_restart(&s_receive, version)) return;
    s_receive.managed = s_managed || offer;
    snprintf(s_receive.offer, sizeof s_receive.offer, "%s", offer ? offer : "");
    ESP_LOGW(TAG, "%s: restarting to receive %s with no app started", why, version);
    vTaskDelay(pdMS_TO_TICKS(1500));    /* the failure's report and log drain */
    panel_restart_planned();
}

void panel_ota_receive_restart(const char *version, const char *why) { receive_restart(version, why, NULL); }

const char *ctrl_update_offer(const char *url, panel_ota_cb_t progress);   // namecheck: ok the ctrl_ seam names every core answer a capability asks for

/* Two asks a minute apart, never more: each one reports, and every report restarts the screen's 120 s. */
static bool offer_again(void)
{
    static uint8_t asked;
    if (!panel_ota_receive_only() || !s_receive.offer[0]) return false;
    if (asked < 2 && !ctrl_update_offer(s_receive.offer, s_cb)) asked++;
    return true;
}

void panel_ota_leave_receive_only(void)
{
    ESP_LOGW(TAG, "no update to receive: restarting with every app");
    panel_restart_planned();
}

/* True when this boot was made to receive `version`. */
static bool receives(const char *version)
{
    return panel_ota_receive_only() && !strncmp(s_receive.version, version, sizeof s_receive.version - 1);
}
#else
static bool receives(const char *version) { (void) version; return false; }
static bool offer_again(void) { return false; }
#endif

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
        panel_config_settle();   /* @req DEV-46: the configuration keys a rollback needed go now */
        nvs_handle_t handle;
        if (!power_flash_blocked() && nvs_open(OTA_SPACE, NVS_READWRITE, &handle) == ESP_OK) {
            nvs_erase_key(handle, "tried");
            nvs_erase_key(handle, "tries");
            floor_raise(handle);
            nvs_commit(handle);
            nvs_close(handle);
        }
    }
}

void panel_ota_confirm_by_hand(char *reply, size_t size)
{
    if (!panel_ota_unconfirmed()) {
        snprintf(reply, size, "already confirmed");
        return;
    }
    panel_ota_confirm();
    snprintf(reply, size, "confirmed %s", panel_ota_running_version());
}

/* No refusal here: the install already counted a try, and a power cut on probation must not cost the release. */
void panel_ota_rollback(void)
{
    ESP_LOGW(TAG, "%s did not confirm in time - going back to the image before it", panel_ota_running_version());
    panel_nvs_byte_set(OTA_SPACE, "rbwhy", ROLLBACK_DEADLINE);
    esp_ota_mark_app_invalid_rollback_and_reboot();
}

const char *panel_ota_rolled_back(void) { return s_rolled_back; }
const char *panel_ota_rolled_back_why(void) { return ROLLBACK_REASONS[s_rolled_back_why]; }
bool panel_ota_crash_loop(void) { return s_crash_loop; }

/* A probe handover is kept at its first frame and remembered, so a crash loop never sends it back to the probe. @req OTA-20 @req OTA-21 */
void panel_ota_keep_handover(void)
{
    panel_nvs_text_set(OTA_SPACE, "hand", panel_ota_running_version());
    panel_ota_confirm();
}

/* The image has run OTA_STABLE_MS without a reset: its earlier crashes no longer count. @req OTA-21 */
void panel_ota_ran_stable(void)
{
    panel_nvs_erase(OTA_SPACE, "crashes");
}

/* Early in app_main, once NVS is up. A panic or watchdog reset adds to a count that only a stable run clears; at
 * OTA_CRASHES_MAX an image that was installed over the air is marked invalid and the slot before it boots, and its version is
 * refused so the store does not bring it back. A handover is final: it logs the loop and reports it. @req OTA-21 */
void panel_ota_crash_boot(void)
{
    int stored = panel_nvs_byte_get(OTA_SPACE, "crashes", 0);
    uint8_t count = ota_crashes_after((uint8_t) stored, esp_reset_reason());
    if (count != stored) panel_nvs_byte_set(OTA_SPACE, "crashes", count);
    if (!ota_crash_loop(count)) return;
    char hand[sizeof s_refused] = "";
    panel_nvs_text_get(OTA_SPACE, "hand", hand, sizeof hand);
    if (!strcmp(hand, panel_ota_running_version())) {
        s_crash_loop = true;
        ESP_LOGE(TAG, "%u resets by crash in a row: this image was installed from the page, so it stays; flash it again from the page", count);
        return;
    }
    ESP_LOGE(TAG, "%u resets by crash in a row: %s is marked invalid and refused, the image before it boots", count, panel_ota_running_version());
    panel_nvs_erase(OTA_SPACE, "crashes");
    refusal_save(panel_ota_running_version());
    panel_nvs_byte_set(OTA_SPACE, "rbwhy", ROLLBACK_CRASH_LOOP);
    esp_ota_mark_app_invalid_rollback_and_reboot();
    ESP_LOGE(TAG, "there is no image before it to boot");   /* returns only when none is valid */
}

static volatile bool s_origin_answered;

bool panel_ota_origin_answered(void) { return s_origin_answered; }

/* The image the bootloader left behind, for up/health; its tries decide whether it is fetched again. */
static void rolled_back_note(void)
{
    esp_app_desc_t described;
    const esp_partition_t *left = esp_ota_get_last_invalid_partition();
    if (!left || esp_ota_get_partition_description(left, &described) != ESP_OK) return;
    if (!strcmp(described.version, panel_ota_running_version())) return;
    strlcpy(s_rolled_back, described.version, sizeof s_rolled_back);
    int why = panel_nvs_byte_get(OTA_SPACE, "rbwhy", ROLLBACK_UNSAID);
    s_rolled_back_why = why > ROLLBACK_UNSAID && why <= ROLLBACK_CRASH_LOOP ? (uint8_t) why : ROLLBACK_UNSAID;
    ESP_LOGW(TAG, "%s was rolled back; it is tried again until it has failed %d tries", s_rolled_back, OTA_TRIES_MAX);
#if PANEL_UPDATE_CHANNEL
    char name[8] = "";   /* @req OTA-18: a switch to dev whose image rolled back leaves the panel on stable */
    if (panel_nvs_text_get(OTA_SPACE, "ch", name, sizeof name) && !strcmp(name, store_channel_name(STORE_CHANNEL_DEV))) {
        panel_nvs_text_set(OTA_SPACE, "ch", store_channel_name(STORE_CHANNEL_STABLE));
        s_forget_etag = true;
        ESP_LOGW(TAG, "back on the stable channel");
    }
#endif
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
#if PANEL_SIM || PANEL_UPDATE_CHANNEL
/* True when NVS ota/<key> holds a string. */
static bool nvs_named(const char *key)
{
    nvs_handle_t handle;
    size_t length = 0;
    if (nvs_open(OTA_SPACE, NVS_READONLY, &handle) != ESP_OK) return false;
    bool named = nvs_get_str(handle, key, NULL, &length) == ESP_OK && length > 1;
    nvs_close(handle);
    return named;
}
#endif

static void manifest_url(char *out, size_t n)
{
    bool pinned = panel_nvs_text_get(OTA_SPACE, "url", out, n) && out[0];
#if PANEL_UPDATE_CHANNEL
    char name[8] = "", set[32] = "";   /* @req OTA-18: ota/url, else the manifest of ota/ch, else the default */
    panel_nvs_text_get(OTA_SPACE, "ch", name, sizeof name);
    store_url_set_id(panel_ota_running_version(), set, sizeof set);
    if (!pinned) {
        out[0] = '\0';
    }
    if (store_channel_manifest(out, n, name, set)) {
        return;
    }
#endif
    if (!pinned) {
        strlcpy(out, DEFAULT_MANIFEST, n);
    }
}

#if PANEL_SIM
bool panel_ota_follows_named(void)
{
#if PANEL_UPDATE_CHANNEL
    return nvs_named("url") || nvs_named("ch");
#else
    return nvs_named("url");
#endif
}
#endif

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. What is followed, "pinned" when a console `follow <url>` wins over the channel. Nothing stored is the
 * dev manifest, the one compiled in as the default. */
const char *panel_ota_channel(void)
{
    char name[8] = "";
    store_channel_t channel = STORE_CHANNEL_DEV;
    panel_nvs_text_get(OTA_SPACE, "ch", name, sizeof name);
    store_channel_parse(name, &channel);
    return nvs_named("url") ? "pinned" : store_channel_name(channel);
}

const char *panel_ota_channel_note(void) { return s_channel_note; }

uint32_t panel_ota_channel_serial(void) { return s_channel_serial; }
#endif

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

/* The table a manifest names for this board, NULL when none does; the P4's is told by its running slot, not claimed by the image. @req OTA-11 */
static const char *running_table(void)
{
    if (panel_chain_table()) {
        return "chain-4mb";
    }
#if CONFIG_IDF_TARGET_ESP32P4
    const esp_partition_t *slot = esp_ota_get_running_partition();
    if (slot && slot->size > 0x300000) {
        return "esp32p4";
    }
#endif
    return NULL;
}

/* Why the offer at `url` is not taken: `what` this device needs, `mine`, and what it offers instead. */
static __attribute__((noinline)) bool not_taken(const char *url, const char *what, const char *mine, const char *offered)   /* its buffer is off the stack before TLS */
{
    char shown[STORE_URL_SHOWN];
    ESP_LOGW(TAG, "<Redact>%s</Redact>: %s '%s' (it offers '%s') - not installing", store_url_shown(url, shown), what, mine ? mine : "?",
             offered ? offered : "?");
    return false;
}

/* Whether a parsed manifest names an image for this device; fills `version` and `bin` when it does. */
static bool manifest_accept(const char *url, const ota_manifest_t *manifest, char *version,
                            size_t version_size, char *bin, size_t bin_size)
{
    /* Which application this image is. The store publishes a
     * channel per composed set, all of them one directory apart in
     * one catalogue, so "followed the wrong channel" is a mistake
     * a person can now make - and its cost would be a panel
     * running a different program that boots, marks itself valid
     * and is not what anybody meant by installing a plugin. A
     * manifest that names no application is accepted: that is
     * every manifest published before this field existed. */
    const esp_app_desc_t *me = esp_app_get_description();
    const char *application = me ? me->project_name : NULL;
    s_why = "nothing published for this panel";
    if (manifest->app && !store_app_ok(manifest->app, application)) {
        return not_taken(url, "no image of", application, manifest->app);
    }
    if (!manifest->offered) {
        /* esp_https_ota checks format, not chip: a wrong-chip image would be written, then refused silently at boot. */
        s_why = "no firmware for this chip here";
        return not_taken(url, "no image published for", PANEL_OTA_TARGET, manifest->target);
    }
    const char *table = running_table();
    if (!store_table_ok(manifest->table, manifest->target, table)) {
        /* @req OTA-11 - otherwise a chain board would order, fail and retry the chip's image at every check. */
        if (!table) s_why = "needs one update over USB first";   /* a chain board is on its own table: USB writes the same one */
        return not_taken(url, "no image for the flash layout", table, manifest->table);
    }
    if (!manifest->version || !manifest->url) return false;
    const char *key = panel_ota_key();
    const char *pick = store_pick_url(key, manifest->image_count, manifest->digests, manifest->urls, manifest->url);
    if (!pick) return not_taken(url, "no image signed by this panel's key", key, NULL);
    strlcpy(version, manifest->version, version_size);
    resolve(url, pick, bin, bin_size);
    return true;
}

typedef enum { MANIFEST_FAILED, MANIFEST_UNCHANGED, MANIFEST_NOTHING, MANIFEST_FOUND } manifest_t;

/* @req OTA-3. False when `url` has no host or its host no address: with no internet a check ends here, before esp-tls
 * logs four lines of its own at every attempt. The host tier's fake client has no resolver to ask. */
static __attribute__((noinline)) bool host_answers(const char *url)   /* its buffer is off the stack before TLS */
{
    char host[128];
    if (!store_url_host(url, host, sizeof host)) return false;
#ifdef ESP_PLATFORM
    struct addrinfo *found = NULL;
    if (getaddrinfo(host, NULL, NULL, &found) != 0 || !found) return false;
    freeaddrinfo(found);
#endif
    return true;
}

/* The reply's ETag into user_data, left empty when it would not fit. */
static esp_err_t etag_seen(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_HEADER && event->user_data && !strcasecmp(event->header_key, "ETag")
        && strlen(event->header_value) < OTA_RHYTHM_ETAG_MAX) {
        strcpy(event->user_data, event->header_value);
    }
    return ESP_OK;
}

#if PANEL_OTA_RECEIVE
/* That the server answered at all, into user_data: a refusal it sent is not one the apps' RAM caused. @req OTA-23 */
static esp_err_t answer_seen(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_HEADER) *(bool *) event->user_data = true;
    return ESP_OK;
}
#endif

/* Up to cap-1 bytes of the response, NUL-terminated; the byte count. */
static int read_body(esp_http_client_handle_t c, char *buf, int cap)
{
    int got = 0, r;
    while (got < cap - 1 && (r = esp_http_client_read(c, buf + got, cap - 1 - got)) > 0) {
        got += r;
    }
    buf[got > 0 ? got : 0] = 0;
    return got;
}

/* @req OTA-2 - before a byte reaches the parser; an image that embeds no key (the host tier too) checks no manifest, as it
 * checks no image. On success the signature line is cut off. */
static bool manifest_trusted(char *body, int *length)
{
#ifdef ESP_PLATFORM
    size_t key_length = 0, signed_length = 0;
    const uint8_t *key = plug_verify_image_key(&key_length);
    if (!key) return true;
    plug_verify_result_t result = plug_verify_manifest(body, (size_t) *length, &signed_length, key, key_length);
    if (result != PLUG_VERIFY_OK) {
        ESP_LOGW(TAG, "manifest refused before parsing: %s", plug_verify_result_name(result));
        return false;
    }
    body[signed_length] = '\0';
    *length = (int) signed_length;
#else
    (void) body;
    (void) length;
#endif
    return true;
}

/* @req HW-21 - this connection is the one that pins
 * CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN at 16,384 bytes for the whole
 * image: GitHub Pages/Fastly was measured serving full-ceiling TLS
 * records for a firmware download and ignoring a max_fragment_length
 * request outright, so the buffer cannot shrink while this call
 * reaches that origin. */
static manifest_t fetch_manifest(const char *url, const char *condition, char *etag, char *version,
                                 size_t version_size, char *bin, size_t bin_size)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = tls_dates_undated,   /* @req SEC-65: the image is signed; a wrong clock never keeps one out */
        .timeout_ms = 10000,
        .event_handler = etag_seen,
        .user_data = etag,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return MANIFEST_FAILED;
    }
    if (condition) esp_http_client_set_header(c, "If-None-Match", condition);
    manifest_t verdict = MANIFEST_FAILED;
    enum { MANIFEST_MAX = 2048 };   /* tools/mksite.py MANIFEST_SIGNED_BYTES: the JSON and its signature line */
    if (esp_http_client_open(c, 0) == ESP_OK) {
        s_why = "the update page gave no usable answer";
        esp_http_client_fetch_headers(c);
        int status = esp_http_client_get_status_code(c);
        ota_reply_t reply = ota_rhythm_reply(status, condition != NULL);
        /* Taken once the status says there is a manifest to read, so it is
         * not held through the handshake, and a 404's page is never read. */
        char *body = reply == OTA_REPLY_READ ? malloc(MANIFEST_MAX) : NULL;
        int got = body ? read_body(c, body, MANIFEST_MAX) : 0;
        if (got > 0 && manifest_trusted(body, &got)) {
            ota_manifest_t *manifest = ota_manifest_read(body, (size_t) got, PANEL_OTA_TARGET);
            if (manifest) {
                s_origin_answered = true;   /* @req OTA-4: what probation waits for */
                verdict = manifest_accept(url, manifest, version, version_size, bin, bin_size) ? MANIFEST_FOUND
                                                                                               : MANIFEST_NOTHING;
                ota_manifest_close(manifest);
            }
        } else if (reply == OTA_REPLY_UNCHANGED) {
            verdict = MANIFEST_UNCHANGED;
        } else {
            ESP_LOGW(TAG, "manifest returned %d", status);
        }
        free(body);
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return verdict;
}

/* The host tier's stand-ins for panel_chain.c and chainload_esp.c. Never weak on a target: a weak definition here would
 * satisfy every reference and panel_chain.o would never be pulled out of the archive. @req OTA-11 @req OTA-15 */
#ifndef ESP_PLATFORM
__attribute__((weak)) uint32_t chain_kept_floor(void) { return 0; }
__attribute__((weak)) bool panel_chain_table(void) { return false; }
__attribute__((weak)) bool panel_chain_install(const char *version, const char *url) { (void) version; (void) url; return false; }
__attribute__((weak)) bool panel_chain_verb(const char *args, const char *self, char *out, size_t n)
{
    (void) args;
    (void) self;
    snprintf(out, n, "@@ERR CHAIN this image cannot chain-load\n");
    return false;
}
__attribute__((weak)) void panel_chain_restart(void) {}
__attribute__((weak)) void panel_chain_boot(void) {}
__attribute__((weak)) bool panel_chain_loader(char project[32], char version[32])
{
    (void) project;
    (void) version;
    return false;
}
__attribute__((weak)) void panel_loader_verb(const char *args, const char *self, char *out, size_t out_size)
{
    (void) args;
    (void) self;
    snprintf(out, out_size, "@@ERR LOADER this image cannot chain-load\n");
}
#endif

/* Said on the glass, and the reason an install stopped. */
static const char *stopped(const char *why)
{
    report(0, why);
    s_again = true;
    return why;
}

#if PANEL_OTA_RECEIVE
/* The transfer itself failed, which the apps' RAM can cause: said, then once more with no app started. @req OTA-23 */
static const char *transfer_failed(const char *version, const char *why)
{
    receive_restart(version, stopped(why), s_offered);
    return why;
}
#else
#define transfer_failed(version, why) stopped(why)
#endif

/* Why this version is not downloaded now, or NULL. @req PWR-4 @req PWR-5 */
static const char *install_gate(const char *version)
{
    if (!power_update_install_allowed()) return stopped("the cell is too low to update - nothing was changed");
    if (tries_spent(version, !PANEL_OTA_RECEIVE)) return refuse(version, "failed too often");   /* without OTA-23, counted here */
    return NULL;
}

/* Half way through the cell sags under the radio: one more reading, once. */
static bool cell_fell(int done, int total, bool *looked)
{
    if (*looked || total <= 0 || done < total / 2) return false;
    *looked = true;
    return !power_update_midway_ok();
}

/* The whole image, reported every five percent; stops early, `fell`, when the cell cannot take the rest. */
static esp_err_t perform_all(esp_https_ota_handle_t image, bool *fell)
{
    int total = esp_https_ota_get_image_size(image), last = -1;
    bool looked = false;
    esp_err_t result;
    while ((result = esp_https_ota_perform(image)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        int done = esp_https_ota_get_image_len_read(image);
        *fell = cell_fell(done, total, &looked);
        if (*fell) return result;
        int pct = total > 0 ? (done * 100) / total : 0;
        if (pct != last && pct % 5 == 0) {
            last = pct;
            report(pct, "downloading");
        }
    }
    return result;
}

/* With OTA-23 a try is counted once the image is whole; without it, install_gate() counted it before the download. */
static void try_count(const char *version)
{
    if (PANEL_OTA_RECEIVE) tries_spent(version, true);
}

/* On a chain-load table the next update partition is the loader's slot: esp_https_ota would write over the loader. */
static const char *chain_download(const char *version, const char *bin)
{
    try_count(version);   /* the loader downloads: counted before it */
    if (!panel_chain_install(version, bin)) return stopped("the loader refused the order - nothing was changed");
    report(100, "handed to the loader - restarting");
    panel_chain_restart();
    return NULL;
}

static __attribute__((noinline)) void say_source(const char *version, const char *bin)   /* its buffer is off the stack before TLS */
{
    char shown[STORE_URL_SHOWN];
    ESP_LOGI(TAG, "%s -> %s from <Redact>%s</Redact>", panel_ota_running_version(), version, store_url_shown(bin, shown));
}

/* SEC-5: in an image built with PANEL_OTA_KEY, esp_https_ota_finish() refuses one its key did not sign. */
/* Downloads and installs the image the manifest names. Everything before this
 * point is deciding whether to; from here on the only outcomes are a reboot
 * into the new firmware or an untouched board; the reason it stopped otherwise. */
static const char *download(const char *version, const char *bin)
{
    say_source(version, bin);
    const char *gated = install_gate(version);
    if (gated) return gated;
    if (panel_chain_table()) return chain_download(version, bin);

    bool answered = !PANEL_OTA_RECEIVE;   /* without OTA-23 every failed begin is said and nothing more */
    esp_http_client_config_t http = {
        .url = bin,
        .crt_bundle_attach = tls_dates_undated,   /* @req SEC-65: the image is signed; a wrong clock never keeps one out */
        .timeout_ms = 20000,
        .keep_alive_enable = true,
#if PANEL_OTA_RECEIVE
        .event_handler = answer_seen,
        .user_data = &answered,
#endif
    };
    esp_https_ota_config_t cfg = {.http_config = &http};
    esp_https_ota_handle_t h = NULL;
    if (esp_https_ota_begin(&cfg, &h) != ESP_OK) {
        return answered ? stopped("download refused") : transfer_failed(version, "download refused");
    }
    esp_app_desc_t img;
    if (esp_https_ota_get_img_desc(h, &img) == ESP_OK) {
        /* Read before the signature is checked: a forged number fails esp_https_ota_finish(), a replayed one is refused here. */
        const char *older = store_version_older(img.version, panel_ota_running_version()) ? "older than the running version"
            : !store_build_number_ok(img.secure_version, running_build_number(), chain_kept_floor())
            ? "built before the newest image this panel ran" : NULL;
        if (older) {
            esp_https_ota_abort(h);
            return refuse(version, older);
        }
    }
    bool fell = false;
    esp_err_t result = perform_all(h, &fell);
    if (fell) {
        esp_https_ota_abort(h);
        return stopped("the cell sagged below the floor - nothing was changed");
    }
    if (result != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        return transfer_failed(version, "download did not finish - nothing was changed");
    }
    try_count(version);
    esp_err_t fin = esp_https_ota_finish(h);
    if (fin == ESP_ERR_OTA_VALIDATE_FAILED) {
        return refuse(version, "not signed by this panel's key, or damaged");
    }
    if (fin != ESP_OK) {
        return stopped("image rejected");
    }
    report(100, "installed - restarting");
    vTaskDelay(pdMS_TO_TICKS(1500));
    panel_restart_planned();
    return NULL;
}

/* @req OTA-14 */
static void install(const char *version, const char *bin, bool asked)
{
    bool draws = !power_sleeper();   /* @req PWR-5: the glass keeps what it shows; the restart redraws it */
    if (draws && ota_screen_store_clears(version, asked)) ota_screen_begin();   /* before the second TLS session */
    const char *why = download(version, bin);
    if (draws) ota_screen_failed(why);
}

/* The followed manifest's verdict, asked with If-None-Match `condition` unless NULL; the url leaves the stack before an install. */
static __attribute__((noinline)) manifest_t fetch_followed(const char *condition, char *etag, char *version,
                                                           size_t version_size, char *bin, size_t bin_size)
{
    char followed[256];
    free(s_offered);
    s_why = UNREACHED;
    char *offer = s_offered = s_offer;
    bool answered = s_origin_answered;   /* a server's origin is not the one this panel follows: it proves nothing to probation */
    s_offer = NULL;
    if (offer) {
        strlcpy(followed, offer, sizeof(followed));
    } else {
        manifest_url(followed, sizeof(followed));
        if (!host_answers(followed)) return MANIFEST_FAILED;   /* @req OTA-3 */
    }
    manifest_t got = fetch_manifest(followed, condition, etag, version, version_size, bin, bin_size);
    if (offer) {
        s_origin_answered = answered;
    } else {
        note_checked();
    }
    return got;
}

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. The asked channel's manifest, fetched without following it: the channel is stored (and a push approval
 * left over from a bench erased when it is dev) only when the manifest names an image for this panel's own key and
 * chip. The verdict and image are the next check's, so a switch that finds one installs it without a second request. */
static __attribute__((noinline)) manifest_t channel_switch(char *version, size_t version_size, char *bin, size_t bin_size)
{
    store_channel_t channel = (store_channel_t) s_channel_ask;
    bool unpin = s_channel_unpin;
    char url[256], set[32] = "";
    bool answered = s_origin_answered;   /* an origin this panel does not follow yet proves nothing to probation */
    manifest_t got = MANIFEST_FAILED;
    s_channel_ask = -1;
    s_why = UNREACHED;
    free(s_offered);
    s_offered = NULL;
    report(0, "checking");
    store_url_set_id(panel_ota_running_version(), set, sizeof set);
    if (store_channel_url(channel, set, url, sizeof(url))) {
        got = fetch_manifest(url, NULL, NULL, version, version_size, bin, bin_size);
    }
    if (got == MANIFEST_FOUND) {
        panel_nvs_text_set(OTA_SPACE, "ch", store_channel_name(channel));
        if (unpin) panel_nvs_erase(OTA_SPACE, "url");   /* only now: a channel with nothing for this panel keeps the pin */
        if (channel == STORE_CHANNEL_DEV) {
            panel_nvs_erase(OTA_SPACE, "push_ok");
        }
        s_forget_etag = true;
        s_channel_note = "";
        ESP_LOGW(TAG, "now following the %s channel", store_channel_name(channel));
    } else {
        s_origin_answered = answered;
        s_channel_note = s_why;
        ESP_LOGW(TAG, "not switching to the %s channel: %s", store_channel_name(channel), s_channel_note);
    }
    s_channel_serial++;
    return got;
}
#endif

/* A person's check, whose claim panel_ota_start() took: unconditional, said on the glass at each step. */
static __attribute__((noinline)) void manual_check(void)
{
    char version[48] = "", bin[320];
    manifest_t got;
    bool switching = false, again = s_again;
    const char *last = s_outcome;
    if (from_server() && !s_offer) {   /* @req OTA-24 @req OTA-3 */
        report(0, FROM_SERVER);
        panel_ota_release();
        return;
    }
#if PANEL_UPDATE_CHANNEL
    if (s_channel_ask >= 0) {
        switching = true;
        got = channel_switch(version, sizeof(version), bin, sizeof(bin));
    } else
#endif
    {
        report(0, "checking");
        got = fetch_followed(NULL, NULL, version, sizeof(version), bin, sizeof(bin));
    }
    if (got != MANIFEST_FOUND) {
        report(0, s_why);
        s_again = got == MANIFEST_FAILED;
        if (switching) outcome(last, again);   /* the followed channel was not asked: the channel's own note says why @req OTA-18 */
    } else if (!strcmp(version, panel_ota_running_version())) {
        report(100, "already up to date");
        if (switching) outcome("", false);   /* the row under it names the channel now; the check before was the other one's */
    } else if (holding(version)) {
        report(100, "held - not installing");
    } else {
        install(version, bin, true);
    }
    panel_ota_release();
}

static void ota_task(void *arg)
{
    manual_check();
    vTaskDelete(NULL);
}

/* @req OTA-3. Updates are off, but a person's own Check left an image to confirm (OTA-4) or to receive (OTA-23). */
static bool off_unfinished(void)
{
    return panel_ota_source() == UPDATE_SOURCE_OFF && (panel_ota_unconfirmed() || panel_ota_receive_only());
}

/* Why an unattended pass leaves `version` alone, NULL when it installs it: never one already running, refused or held; with
 * updates off only the one a person's Check asked for. @req OTA-3 */
static const char *left_alone(const char *version)
{
    if (!strcmp(version, panel_ota_running_version())) return "already up to date";
    if (!strcmp(version, s_refused)) return s_refused_why;
    if (panel_ota_source() != UPDATE_SOURCE_SITE && !receives(version)) return "";
    return holding(version) ? "held - not installing" : NULL;
}

/* One unattended pass. Its own frame, so a manual check run from the wait below does not stack on these buffers. */
static __attribute__((noinline)) ota_check_t watch_pass(ota_rhythm_t *rhythm)
{
    /* Wi-Fi first because it takes nothing back: the claim is what has to
     * be released again, so it is taken last and only once this pass is
     * actually going to use the partition. */
    if (!ota_rhythm_may_ask(panel_ota_source() == UPDATE_SOURCE_SITE, off_unfinished(), s_managed, s_hold_asked) || !panel_wifi_is_connected() || !panel_ota_claim()) {   /* a hold's TLS handshake would cost RAM it asked to save */
        return OTA_CHECK_SKIPPED;
    }
    if (s_forget_etag) {
        s_forget_etag = false;
        ota_rhythm_remember(rhythm, NULL);
    }
    char version[48] = "", bin[320], etag[OTA_RHYTHM_ETAG_MAX] = "";
    manifest_t got = fetch_followed(ota_rhythm_condition(rhythm), etag, version, sizeof(version), bin, sizeof(bin));
    if (got == MANIFEST_FAILED) {
        if (rhythm->failures == 0) {
            ESP_LOGW(TAG, "update page unreachable - will keep trying quietly, less often each time");
        }
        outcome(s_why, true);
        panel_ota_release();
        return OTA_CHECK_FAILED;
    }
    if (rhythm->failures) {
        ESP_LOGI(TAG, "update page reachable again after %u attempts", (unsigned) rhythm->failures);
    }
    const char *left = got == MANIFEST_FOUND ? left_alone(version) : s_why;
    if (left) {
        static const char *said = "";   /* what the remembered ETag's manifest came to: a 304 says it again */
        if (got != MANIFEST_UNCHANGED) {
            ota_rhythm_remember(rhythm, etag);   /* only a nothing-to-install verdict may be repeated by a 304 */
            said = left;
        }
        outcome(said, false);
    } else {
        ESP_LOGI(TAG, "a newer firmware is published (%s, running %s) - "
                      "installing it", version, panel_ota_running_version());
        report(0, "updating");
        install(version, bin, false);      /* reboots, or leaves the board untouched */
    }
    panel_ota_release();
    return OTA_CHECK_REACHED;
}

bool panel_ota_wake_check(void)
{
    if (!s_watch || !panel_wifi_is_connected()) return false;
    s_wake_check = true;
    watch_kick();
    return true;
}

void panel_ota_channel_changed(void)
{
    s_forget_etag = true;
    if (!s_watch) return;
    s_check_now = true;
    watch_kick();
}

/* A kick is a person's check, a sleeping panel's own at a wake, or both: one job clears both. */
static void run_asked(ota_rhythm_t *rhythm)
{
    if (s_person_check) {
        s_person_check = false;
        manual_check();
    }
    if (s_wake_check) {
        s_wake_check = false;
        ota_check_t outcome = watch_pass(rhythm);
        ota_rhythm_next(rhythm, outcome, false);
        power_update_finished(outcome == OTA_CHECK_REACHED);
    }
}

/* The watch: a check a minute after the network first came up, then hourly at this boot's own phase, installed
 * unasked when it differs; probation undoes a bad image, and an unreachable page is logged on entry and exit only.
 * A timer and a job on the plug worker, so no task holds a stack between checks. @req DEV-54 */
static esp_timer_handle_t s_watch_timer, s_watch_retry;
static ota_rhythm_t s_rhythm;
static bool s_watch_started;
static volatile bool s_due;

static void watch_job(void *unused);

/* A refused submit is a job already queued or running; the retry covers a flag it read too early. */
static void watch_kick(void)
{
    if (!plug_submit_firmware(watch_job, NULL)) {
        esp_timer_stop(s_watch_retry);
        esp_timer_start_once(s_watch_retry, 1000 * 1000);
    }
}

static void watch_due(void *unused)
{
    (void) unused;
    s_due = true;
    watch_kick();
}

static void watch_retry(void *unused)
{
    (void) unused;
    watch_kick();
}

static void watch_arm(uint32_t seconds)
{
    esp_timer_stop(s_watch_timer);
    esp_timer_start_once(s_watch_timer, (uint64_t) seconds * 1000 * 1000);
}

static void watch_job(void *unused)
{
    (void) unused;
    if (!s_watch_started) {
        s_watch_started = true;
        ota_rhythm_begin(&s_rhythm, esp_random());
        /* Verifies the image the bootloader left behind, signature included: far more stack than an event task has. @req OTA-22 */
        refusal_load();
        rolled_back_note();
#if PANEL_OTA_RECEIVE
        if (panel_ota_receive_only()) s_managed = s_receive.managed;
#endif
        uint32_t first_seconds = panel_ota_receive_only() ? 5 : OTA_RHYTHM_BOOT_SECONDS;   /* @req OTA-23 */
        ESP_LOGI(TAG, "running %s, checking for a newer one in %u s, then hourly%s",
                 panel_ota_running_version(), (unsigned) first_seconds,
                 held() ? " - holding: a hand build is not replaced by the store" : "");
        watch_arm(first_seconds);
        return;
    }
    /* A person's check runs mid-wait and leaves the schedule alone; a followed channel ends the wait. */
    run_asked(&s_rhythm);
    if (s_check_now) {
        s_check_now = false;
        s_due = true;
    }
    if (!s_due) {
        return;
    }
    s_due = false;
    uint32_t wait_seconds = OTA_RHYTHM_BOOT_SECONDS;
    if (!offer_again() && !power_updates_follow_wakes()) {   /* a sleeper checks at a wake, by the clock in its record */
        ota_check_t outcome = watch_pass(&s_rhythm);
        wait_seconds = ota_rhythm_next(&s_rhythm, outcome, panel_ota_unconfirmed());
        if (outcome == OTA_CHECK_REACHED) ESP_LOGI(TAG, "next manifest check in %u s", (unsigned) wait_seconds);
    }
    watch_arm(wait_seconds);
}

void panel_ota_watch_start(void)
{
    const esp_timer_create_args_t due = {.callback = watch_due, .name = "ota_due"};
    const esp_timer_create_args_t retry = {.callback = watch_retry, .name = "ota_retry"};
    if (s_watch || esp_timer_create(&due, &s_watch_timer) != ESP_OK || esp_timer_create(&retry, &s_watch_retry) != ESP_OK) {
        return;
    }
    s_watch = true;
    watch_kick();
}

/* A check for the claim this caller holds: the watch task runs it, or a task of its own when there is no watch. */
static void start_claimed(panel_ota_cb_t progress)
{
    s_cb = progress;
    if (s_watch) {
        s_person_check = true;
        watch_kick();
        return;
    }
    /* No watch yet (the bench never starts one): a task of its own, as before. */
    if (xTaskCreate(ota_task, "ota", OTA_STACK, NULL, 4, NULL) != pdPASS) {
        /* Nothing will run, so nothing will release it. A claim leaked here
         * would stop every later update on this boot, including the watch. */
        ESP_LOGE(TAG, "could not start the update task");
        free(s_offer);   /* else the next store check would follow a server's offer */
        s_offer = NULL;
        panel_ota_release();
        report(0, "could not start the update");
    }
}

void panel_ota_start(panel_ota_cb_t progress)
{
    /* Same order as the watch: the network check first, because failing it
     * costs nothing, then the claim, which has to be given back on every path
     * that does not reach a check. */
    if (!panel_wifi_is_connected()) {
        outcome("no network yet", true);
        if (progress) {
            progress(0, "no network yet");
        }
        return;
    }
    if (!panel_ota_claim()) {
        return;
    }
#if PANEL_UPDATE_CHANNEL
    s_channel_ask = -1;   /* @req OTA-18: a plain check never runs a switch whose task could not start */
#endif
    start_claimed(progress);
}

/* @req OTA-24. A server's offer: one check of the signed manifest at `url`, made as a person's, storing nothing. Only an
 * image that checks signatures takes one, since the signature, not the origin, says the bytes are ours. Any other word
 * says the server manages the panel, an empty one that it no longer does; the store is asked again after that or a reboot. */
const char *ctrl_update_offer(const char *url, panel_ota_cb_t progress)   // namecheck: ok the ctrl_ seam names every core answer a capability asks for
{
#ifdef ESP_PLATFORM
    size_t key_length = 0;
    if (!plug_verify_image_key(&key_length)) return "this image checks no signature";   /* the word too: it could take no offer */
#endif
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {   /* the server's standing word, kept in RAM only */
        s_managed = *url;
        ESP_LOGI(TAG, "%s", s_managed ? "updates come from this panel's server" : "updates come from the store");
        return NULL;
    }
    if (panel_ota_source() == UPDATE_SOURCE_OFF) return "updates are off on this panel";   /* @req OTA-3 */
    if (!panel_wifi_is_connected()) return "no network yet";
    if (strlen(url) >= OTA_OFFER_URL_SIZE) return "the offer's url is too long";   /* a receive-only boot must hold it whole */
    if (!panel_ota_claim()) return "an update is running";
    s_offer = strdup(url);
    if (!s_offer) {
        panel_ota_release();
        return "no memory";
    }
#if PANEL_UPDATE_CHANNEL
    s_channel_ask = -1;
#endif
    start_claimed(progress);
    return NULL;
}

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. NULL once a switch to `name` is under way, else why it was refused here and now. A switch to dev is
 * refused while an agent controls the panel (DEV-41): a touch it sent cannot be told from the owner's. It never lifts
 * a hold. `unpin` lets it start from a pinned address, which the OTA task erases only with the switch. */
static const char *channel_ask(const char *name, bool unpin)
{
    store_channel_t channel;
    if (!store_channel_parse(name, &channel)) return "no such channel";
    if (nvs_named("url") && !unpin) return "pinned address";
    if (held()) return "hand build - held";
    if (from_server()) return FROM_SERVER;   /* @req OTA-3: the switch would never run */
    if (channel == STORE_CHANNEL_DEV && panel_agent_control_taken()) return "an agent controls this panel";
    if (!panel_wifi_is_connected()) return "no network yet";
    if (!panel_ota_claim()) return "an update is running";
    s_channel_note = "";
    s_channel_ask = channel;
    s_channel_unpin = unpin;
    start_claimed(NULL);
    return NULL;
}

const char *panel_ota_channel_ask(const char *name) { return channel_ask(name, false); }

/* @req OTA-18. Leaves the pinned address for Production: the same switch, whose fetch of Production's manifest decides;
 * a manifest with nothing for this panel keeps the pin. */
const char *panel_ota_unpin(void)
{
    if (panel_agent_control_taken()) return "an agent controls this panel";
    return channel_ask("stable", true);
}
#endif
