/* @req HW-73 @req SEC-22 @req PLG-140
 * A crash while a board-settings change is on trial, against doc_guard's boot-loop guard: doc_guard_boot() runs
 * first and only counts the strike; screen_confirm_boot() then puts the last confirmed configuration back and
 * restarts (a software reset, never a strike); a document that crashes again on that configuration is barred.
 * Then the script's side (PLG-140): the strikes a stalled script, or a watchdog reset with a script running, count.
 *
 *     cc -Wall -Wextra -Werror -DESP_PLATFORM -o test_confirm_guard test_confirm_guard.c -Iguard_shim -I../main \
 *        -I../../plugin/host/shim && ./test_confirm_guard
 */
#include "../main/pass_gauge.c"
#include "../main/doc_guard.c"
#include "../main/screen_confirm.c"
#include "fake_panel_nvs.h"

static int fails;
#define CHECK(condition, what) do { if (!(condition)) { printf("  FAIL  %s\n", what); fails++; } else { printf("  ok    %s\n", what); } } while (0)

/* ---- what the two reach outside themselves -------------------------------------------------------------------- */
uint32_t panel_lv_assert_restarted;   // namecheck: ok lv_assert_hook.c owns the name
esp_log_level_t host_log_level = ESP_LOG_ERROR;
static esp_reset_reason_t s_reason;
esp_reset_reason_t esp_reset_reason(void) { return s_reason; }

static panel_config_t s_current, s_previous;
static bool s_have_previous, s_restart_asked;
esp_err_t panel_config_keep_previous(void) { s_previous = s_current; s_have_previous = true; return ESP_OK; }
esp_err_t panel_config_store(const panel_config_t *config) { s_current = *config; return ESP_OK; }
esp_err_t panel_config_load(panel_config_t *config) { *config = s_current; return ESP_OK; }
esp_err_t panel_config_forget(void) { return ESP_OK; }
esp_err_t panel_config_restore(char *id, size_t size)
{
    if (!s_have_previous) {
        return ESP_ERR_NOT_FOUND;
    }
    panel_config_t was = s_current;
    s_current = s_previous;
    s_previous = was;
    snprintf(id, size, "%s", s_current.id);
    return ESP_OK;
}
esp_err_t panel_config_previous(panel_config_t *config) { *config = s_previous; return s_have_previous ? ESP_OK : ESP_ERR_NOT_FOUND; }
esp_err_t panel_config_forget_previous(void) { memset(&s_previous, 0, sizeof(s_previous)); return ESP_OK; }
int panel_setup_line(const panel_config_t *config, char *out, size_t size) { return snprintf(out, size, "id=%s", config->id); }
bool panel_setup_key_confirms(const char *key) { (void) key; return true; }
void panel_ota_confirm(void) {}
void panel_trial_guard_start(int seconds) { (void) seconds; }
void panel_trial_guard_stop(void) {}
void panel_confirm_wake(void) {}
void panel_confirm_restart(void) { s_restart_asked = true; }
void panel_setup_mqtt_connected(void) {}
const char *panel_confirm_firmware(void) { return "test"; }
bool panel_ota_unconfirmed(void) { return false; }   /* a USB flash: no probation */
void panel_confirm_random(uint8_t *out, size_t size) { memset(out, 9, size); }

static panel_config_t board(const char *id)
{
    panel_config_t config;
    memset(&config, 0, sizeof(config));
    snprintf(config.id, sizeof(config.id), "%s", id);
    return config;
}

/* One boot of app_main's order: doc_guard first, then the trial; a revert asks for a software restart. */
static confirm_boot_t boot(esp_reset_reason_t reason)
{
    s_reason = reason;
    s_restart_asked = false;
    doc_guard_boot();
    return screen_confirm_boot();
}

static void reset_all(void)
{
    fake_nvs_reset();
    memset(&s_rec, 0, sizeof(s_rec));
    s_current = board("confirmed");
    s_have_previous = false;
    digest_note("kept", &s_current);   /* the glass confirmed it once */
    boot(ESP_RST_POWERON);
}

#define DOCUMENT 0x0123456789abcdefULL

static void test_document_crashes_mid_trial(void)
{
    printf("a document crashes the panel while a change is on trial\n");
    reset_all();
    panel_config_t next = board("tried");
    panel_settings_propose(&next, "serial", false);
    CHECK(boot(ESP_RST_SW) == CONFIRM_BOOT_ASK, "the trial boot asks the glass");
    CHECK(doc_guard_admit(DOCUMENT), "the app's document goes up meanwhile");
    CHECK(boot(ESP_RST_PANIC) == CONFIRM_BOOT_REVERT && s_restart_asked, "it crashes: the next boot reverts the change and restarts");
    CHECK(s_rec.strikes == 1 && s_rec.strike_id == DOCUMENT && s_rec.barred_id == 0, "doc_guard counted one strike, ran first, barred nothing");
    CHECK(boot(ESP_RST_SW) == CONFIRM_BOOT_NOTHING && !strcmp(s_current.id, "confirmed"), "the revert's restart is no strike; back on the confirmed configuration");
    CHECK(screen_confirm_queued(NULL, NULL) == 1, "the failed change is reported once");
    CHECK(doc_guard_admit(DOCUMENT), "the document goes up again on the confirmed configuration");
    boot(ESP_RST_PANIC);
    CHECK(!doc_guard_admit(DOCUMENT), "it crashes again: the document is barred");
    CHECK(!strcmp(s_current.id, "confirmed") && screen_confirm_queued(NULL, NULL) == 1, "the configuration stays the confirmed one, no second report");
}

static void test_configuration_crashes(void)
{
    printf("the tried configuration itself crashes the panel, before any document\n");
    reset_all();
    panel_config_t next = board("crashes");
    panel_settings_propose(&next, "serial", false);
    boot(ESP_RST_SW);
    CHECK(boot(ESP_RST_PANIC) == CONFIRM_BOOT_REVERT && s_rec.strikes == 0, "reverted; no document was up, so no strike");
    boot(ESP_RST_SW);
    CHECK(!strcmp(s_current.id, "confirmed") && doc_guard_admit(DOCUMENT), "back on the confirmed one, and the document is not blamed");
}

/* The display loop passes for DOC_GUARD_SETTLE_MS with the document up. */
static void settled(void)
{
    doc_guard_rendered();
    doc_guard_passed(1000);
    doc_guard_passed(1000 + DOC_GUARD_SETTLE_MS);
}

static void test_document_settles(void)
{
    printf("a document that crashed once and then stays up\n");
    reset_all();
    panel_config_t next = board("tried");
    panel_settings_propose(&next, "serial", false);
    boot(ESP_RST_SW);
    doc_guard_admit(DOCUMENT);
    boot(ESP_RST_PANIC);
    boot(ESP_RST_SW);
    doc_guard_admit(DOCUMENT);
    settled();   /* DOC_GUARD_SETTLE_MS passed with it up */
    boot(ESP_RST_PANIC);   /* a later, unrelated crash */
    CHECK(doc_guard_admit(DOCUMENT), "forgiven once it stayed up: one crash later is no second strike");
}

/* `passes_ms` ends the passes of one boot, 0 ends the list; then the task watchdog resets. */
static bool admitted_after(const uint32_t *passes_ms)
{
    CHECK(doc_guard_admit(DOCUMENT), "the document goes up");
    doc_guard_rendered();
    for (; *passes_ms; passes_ms++) {
        doc_guard_passed(*passes_ms);
    }
    boot(ESP_RST_TASK_WDT);
    return doc_guard_admit(DOCUMENT);
}

static void test_settles_by_passes(void)
{
    printf("a document settles by finished passes, not by time\n");
    static const uint32_t none[] = {0}, one[] = {40000, 0}, slow[] = {25000, 50000, 0};
    reset_all();
    CHECK(admitted_after(none) && s_rec.strikes == 1, "no pass finished: one strike");
    CHECK(!admitted_after(none), "again: set aside");
    reset_all();
    CHECK(admitted_after(one) && s_rec.strikes == 1, "one late pass only starts its clock: one strike");
    CHECK(!admitted_after(one), "again: set aside");
    reset_all();
    for (int boot_count = 0; boot_count < 4; boot_count++) {
        CHECK(admitted_after(slow) && !s_rec.strikes, "a panel that needs 25 s for a pass settles it all the same");
    }
}

#define OTHER 0x00fedcba98765432ULL

/* One boot of a document with a script: restart, put up, and the script asks to start; true when it may. */
static bool boot_with_script(esp_reset_reason_t reason, uint64_t id)
{
    boot(reason);
    CHECK(doc_guard_admit(id), "the document itself goes up");
    return doc_guard_script_allowed();
}

static void test_script_stalls_every_boot(void)
{
    printf("a retained document whose script stalls on every boot\n");
    reset_all();
    CHECK(boot_with_script(ESP_RST_SW, DOCUMENT), "boot 1: the script starts");
    doc_guard_script_stalled();
    settled();   /* it stayed up past DOC_GUARD_SETTLE_MS: crash strikes are forgiven, a stall is not */
    CHECK(boot_with_script(ESP_RST_SW, DOCUMENT), "boot 2: one stall is no bar");
    doc_guard_script_stalled();
    CHECK(!boot_with_script(ESP_RST_SW, DOCUMENT), "boot 3: two stalls bar its script, and the document goes up");
    CHECK(!boot_with_script(ESP_RST_SW, DOCUMENT), "boot 4: still barred, the stall is not counted again");
    CHECK(s_rec.stalls == DOC_GUARD_STRIKES && s_rec.barred_id == 0, "the counter holds at the limit; the document is not barred");
    CHECK(boot_with_script(ESP_RST_SW, OTHER), "another document's script runs");
    CHECK(!boot_with_script(ESP_RST_SW, DOCUMENT), "the barred one stays barred while it is not replaced");
    boot_with_script(ESP_RST_SW, OTHER);
    doc_guard_script_stalled();
    CHECK(s_rec.stalls == 1 && boot_with_script(ESP_RST_SW, DOCUMENT), "a stall of the other document starts the first one's count afresh");
}

static bool s_script_barred;
bool plug_script_barred(void) { return s_script_barred; }   /* the app's that shows a typed server's design. @req SEC-72 */

static void test_typed_server_runs_no_script(void)
{
    printf("a design from a server a person typed\n");
    reset_all();
    s_script_barred = true;
    CHECK(!boot_with_script(ESP_RST_SW, DOCUMENT) && !s_rec.stalls, "it goes up, its script is not run, and nothing is held against it");
    s_script_barred = false;
    CHECK(doc_guard_script_allowed(), "the same design from Home Assistant runs its script");
}

static void test_good_script_never_barred(void)
{
    printf("a document whose script never stalls\n");
    reset_all();
    for (int boot_count = 0; boot_count < 5; boot_count++) {
        CHECK(boot_with_script(ESP_RST_SW, DOCUMENT), "its script starts on every boot");
        settled();
    }
    CHECK(boot_with_script(ESP_RST_POWERON, DOCUMENT) && !s_rec.stalls && !s_rec.strikes, "nothing counted against it");
}

static void test_watchdog_with_script_running(void)
{
    printf("a watchdog reset while a script ran, in a place the stall guard cannot suspend\n");
    reset_all();
    CHECK(boot_with_script(ESP_RST_SW, DOCUMENT), "the script starts");
    settled();   /* past the settle time: the restart-loop strike no longer covers it */
    CHECK(boot_with_script(ESP_RST_TASK_WDT, DOCUMENT) && s_rec.stalls == 1 && !s_rec.strikes, "reset 1: a stall against it, no crash strike");
    CHECK(!boot_with_script(ESP_RST_TASK_WDT, DOCUMENT) && s_rec.stalls == DOC_GUARD_STRIKES, "reset 2: its script is barred");

    reset_all();
    doc_guard_admit(DOCUMENT);   /* a document with no script up at the reset */
    settled();
    CHECK(boot_with_script(ESP_RST_TASK_WDT, DOCUMENT) && !s_rec.stalls, "a watchdog reset with no script running counts no stall");
    CHECK(boot_with_script(ESP_RST_PANIC, DOCUMENT) && !s_rec.stalls, "a panic with a script running is no stall");
    reset_all();
    doc_guard_admit(0);
    doc_guard_script_stalled();
    doc_guard_script_stalled();
    CHECK(!s_rec.stalls && doc_guard_script_allowed(), "a view with no identity is never blamed");
}

int main(void)
{
    test_document_crashes_mid_trial();
    test_configuration_crashes();
    test_document_settles();
    test_settles_by_passes();
    test_script_stalls_every_boot();
    test_typed_server_runs_no_script();
    test_good_script_never_barred();
    test_watchdog_with_script_running();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
