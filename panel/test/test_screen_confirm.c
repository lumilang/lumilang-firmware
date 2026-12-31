/* @req HW-73 @req HW-72 @req HW-195 @req HW-196 @req OTA-19
 * screen_confirm.c against a fake NVS and configuration pair: propose, confirm, timeout, wrong digits, revert, a
 * restart mid-confirm, a live proposal, a second proposal on trial, no previous configuration, restore; the first boot
 * after an install, built in or stored without a proposal; a resistive panel fitted by the test; the report's queue,
 * its bound and drop count, sharing off; and what a report carries.
 *
 *     cc -Wall -Wextra -Werror -o test_screen_confirm test_screen_confirm.c -I../main -I../../plugin/host/shim -lm && ./test_screen_confirm
 */
#include "../main/screen_confirm.c"

#define board_io_touch_read real_touch_read   /* the oracle below reads through wrong rules too: the board's own under another name */
#include "../../components/board_io/board_io_orient.c"
#undef board_io_touch_read

#include <assert.h>

static int fails;
#define CHECK(condition, what) do { if (!(condition)) { printf("  FAIL  %s\n", what); fails++; } else { printf("  ok    %s\n", what); } } while (0)

#include "fake_panel_nvs.h"

/* ---- the configuration pair (panel_config.c's) ------------------------------------------------------------------ */
static panel_config_t s_current, s_previous, s_built_in;
static bool s_have_current, s_have_previous, s_kept_any;
static int s_restarts, s_wakes, s_mqtt_said, s_confirms, s_guard_starts, s_guard_stops;
static bool s_guard_on;   /* panel_wdog.c's trial guard: the timer and the watchdog user */

static panel_config_t board(const char *id)
{
    panel_config_t config;
    memset(&config, 0, sizeof(config));
    snprintf(config.id, sizeof(config.id), "%s", id);
    config.width = 480;
    config.height = 480;
    memset(config.touch_calibration, -1, sizeof(config.touch_calibration));
    return config;
}

esp_err_t panel_config_keep_previous(void)
{
    s_previous = s_current;
    s_have_previous = s_have_current;
    s_kept_any = true;
    return ESP_OK;
}
static bool s_store_fails;   /* NVS refuses the write */
esp_err_t panel_config_store(const panel_config_t *config)
{
    if (s_store_fails) {
        return ESP_FAIL;
    }
    s_current = *config;
    s_have_current = true;
    return ESP_OK;
}
/* Nothing stored reads the image's built-in configuration: none (no id) unless a test gives one. */
esp_err_t panel_config_load(panel_config_t *config)
{
    *config = s_have_current ? s_current : s_built_in;
    return s_have_current ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_previous(panel_config_t *config)
{
    *config = s_previous;
    return s_kept_any && s_have_previous ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t panel_config_forget_previous(void)
{
    s_have_previous = false;
    s_kept_any = true;   /* an empty panelprev: a restore finds it and ends not set up */
    return ESP_OK;
}
esp_err_t panel_config_forget(void)
{
    s_have_current = false;
    return ESP_OK;
}
esp_err_t panel_config_restore(char *id, size_t size)
{
    if (!s_kept_any) {
        return ESP_ERR_NOT_FOUND;
    }
    panel_config_t was = s_current;
    bool had = s_have_current;
    s_current = s_previous;
    s_have_current = s_have_previous;
    s_previous = was;
    s_have_previous = had;
    snprintf(id, size, "%s", s_have_current ? s_current.id : "");
    return ESP_OK;
}
static bool s_new_field;   /* the setup line grew a field every stored configuration now says */
static bool s_free_field;  /* ... one that never asks: batt, as panel_setup.c's table classes it */
bool panel_setup_key_confirms(const char *key) { return strcmp(key, "batt"); }
int panel_setup_line(const panel_config_t *config, char *out, size_t size)
{
    if (s_new_field) {
        return snprintf(out, size, "id=%s w=%d h=%d batt=-1,0,-1,0 pin=%d", config->id, config->width, config->height, config->sig[0]);
    }
    const int *fit = config->touch_calibration;
    int length = fit[0] != -1
        ? snprintf(out, size, "id=%s ctrl=ILI9341 bus=spi w=%d h=%d tctrl=XPT2046 tcs=33 tcal=%d,%d,%d,%d,%d", config->id,
                   config->width, config->height, fit[0], fit[1], fit[2], fit[3], fit[4])
        : snprintf(out, size, "id=%s ctrl=ST7701 bus=rgb w=%d h=%d tsda=19 tscl=45 tctrl=GT911 swap_xy=%d tswap_xy=%d tmirror_x=%d tmirror_y=%d",
                   config->id, config->width, config->height, config->swap_xy ? 1 : 0, config->touch_swap_axes ? 1 : 0,
                   config->touch_mirror_x ? 1 : 0, config->touch_mirror_y ? 1 : 0);
    if (config->rgb.pclk_hz) {
        length += snprintf(out + length, size - (size_t) length, " rgb=%d", config->rgb.pclk_hz);
    }
    if (s_free_field || config->battery[0] != 0) {
        length += snprintf(out + length, size - (size_t) length, " batt=%d,0,-1,0", config->battery[0]);
    }
    return length;
}
static int s_guard_seconds;
static bool s_updated;   /* the image is on probation: an update over the air */
bool panel_ota_unconfirmed(void) { return s_updated; }
void panel_ota_confirm(void) { s_confirms++; s_updated = false; }
void panel_ota_confirm_by_hand(char *reply, size_t size) { (void) reply; (void) size; }
void panel_trial_guard_start(int seconds) { s_guard_on = true; s_guard_starts++; s_guard_seconds = seconds; }
void panel_trial_guard_stop(void) { s_guard_on = false; s_guard_stops++; }
void panel_confirm_wake(void) { s_wakes++; }
void panel_confirm_restart(void) { s_restarts++; }
void panel_setup_mqtt_connected(void) { s_mqtt_said++; }
static const char *s_firmware = "0.9.0+launcher.abc1234";
const char *panel_confirm_firmware(void) { return s_firmware; }
static uint8_t s_random = 1;
void panel_confirm_random(uint8_t *out, size_t size)
{
    for (size_t at = 0; at < size; at++) {
        out[at] = s_random++;
    }
}

static void reset(void)
{
    fake_nvs_reset();
    s_keep = s_undo = NULL;   /* a restart clears what a live try was holding */
    s_current = board("confirmed-board");
    s_have_current = true;
    s_have_previous = s_kept_any = false;
    memset(&s_built_in, 0, sizeof(s_built_in));
    s_restarts = s_wakes = s_mqtt_said = s_confirms = s_guard_starts = s_guard_stops = 0;
    s_guard_on = false;
    s_updated = s_store_fails = false;
    s_new_field = s_free_field = false;
    s_firmware = "0.9.0+launcher.abc1234";
    digest_note("kept", &s_current);   /* the glass confirmed it once */
}

static bool pending(void) { return panel_nvs_byte_get("setuprvt", "pend", 0) != 0; }

/* The newest queued body, copied out. */
static char s_last[CONFIRM_REPORT_MAX];
static bool keep_last(const char *body, void *context)
{
    (void) context;
    snprintf(s_last, sizeof(s_last), "%s", body);
    return true;
}
static const char *last_report(void)
{
    s_last[0] = '\0';
    screen_confirm_queued(keep_last, NULL);
    return s_last;
}

static const confirm_geometry_t SQUARE = {.width = 480, .height = 480, .target = 74, .round = false};

/* A person touching the middle of each target as it is shown, `count` times. */
static void touch_shown(confirm_ask_t *ask, int count)
{
    for (int _ = 0; _ < count; _++) {
        int x, y;
        confirm_corner_box(&SQUARE, confirm_ask_target(ask), &x, &y);
        confirm_ask_touch(ask, x + SQUARE.target / 2, y + SQUARE.target / 2, &SQUARE, 0);
    }
}

static bool source_is(const char *want);

static void test_boot_steps(void)
{
    printf("the boot step\n");
    CHECK(confirm_boot_step(false, 5) == CONFIRM_BOOT_NOTHING, "nothing on trial: nothing to do");
    CHECK(confirm_boot_step(true, 1) == CONFIRM_BOOT_ASK, "the first boot of a proposal asks");
    CHECK(confirm_boot_step(true, 2) == CONFIRM_BOOT_REVERT, "a second boot reverts: an unconfirmed one never survives a restart");
}

static void kept_report(void);

static void test_kept(void)
{
    printf("propose, boot, four corners: kept\n");
    reset();
    panel_config_t next = board("new-board");
    CHECK(panel_settings_propose(&next, "serial", false) == ESP_OK, "proposed");
    CHECK(pending() && !strcmp(s_current.id, "new-board") && !strcmp(s_previous.id, "confirmed-board"),
          "stored, on trial, the confirmed one kept");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && s_wakes == 1, "its first boot asks the glass");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "42", 0);
    touch_shown(&ask, 3);
    CHECK(ask.state == CONFIRM_ASKING && ask.step == 3, "three targets, each as it is shown, are not enough");
    confirm_ask_touch(&ask, 240, 240, &SQUARE, 0);
    CHECK(ask.state == CONFIRM_ASKING && ask.misses == 1, "a touch beside the target shown is a miss, counted");
    touch_shown(&ask, 1);
    CHECK(ask.state == CONFIRM_KEPT, "the fourth keeps it");
    CHECK(ask.touch_count == 5 && !ask.touches[3].hit && ask.touches[4].hit, "every press is kept as evidence, the miss too");
    screen_confirm_verdict(&ask);
    CHECK(!pending() && !strcmp(s_current.id, "new-board") && s_restarts == 0, "kept: trial over, no restart");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "and the next boot asks nothing");
    kept_report();
}

/* What test_kept() left: the report and the up/setup note. */
static void kept_report(void)
{
    const char *report = last_report();
    CHECK(strstr(report, "\"ok\":true") && strstr(report, "\"input\":\"touch\"") && !strstr(report, "reason") && strstr(report, "id=new-board"),
          "the report says kept, by touch, with the new line");
    CHECK(strstr(report, "\"evidence\":{\"w\":480,\"h\":480,\"dpi\":0,\"target\":74,\"round\":false,\"rotation\":0,"
                         "\"order\":[1,2,3,0]") && strstr(report, "[0,0,0,-1,-1,240,240,-1,0,0]"),
          "with the events: the screen, the order shown, and the miss where it landed, its raw point unknown here");
    char panel[33] = "";
    CHECK(panel_nvs_text_get("prefs", "pid", panel, sizeof(panel)) && strlen(panel) == 32 && strstr(report, panel),
          "and the panel's random id, drawn at its first kept configuration");
    CHECK(s_mqtt_said == 1 && panel_nvs_text_get("setuprvt", "why", s_last, sizeof(s_last)) && strstr(s_last, "\"confirmed\":true"),
          "up/setup gets {\"confirmed\":true}");
}

static void test_timeout(void)
{
    printf("propose, boot, two corners, the countdown runs out: reverted\n");
    reset();
    panel_config_t next = board("mirrored");
    panel_settings_propose(&next, "mqtt", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 1000, "42", 0);
    touch_shown(&ask, 2);   /* shuffle 0 shows top-right, bottom-right, bottom-left, top-left */
    confirm_ask_tick(&ask, 1000 + CONFIRM_SECONDS * 1000 - 1);
    CHECK(ask.state == CONFIRM_ASKING && confirm_seconds_left(&ask, 1000 + 29001) == 1, "still asking a millisecond before");
    confirm_ask_tick(&ask, 1000 + CONFIRM_SECONDS * 1000);
    CHECK(ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_TIMEOUT, "at 30 s it is reverted, timed out");
    ask.elapsed_ms = CONFIRM_SECONDS * 1000;
    screen_confirm_verdict(&ask);
    CHECK(!strcmp(s_current.id, "confirmed-board") && !pending() && s_restarts == 1, "the confirmed one is back, and the panel restarts");
    const char *report = last_report();
    CHECK(strstr(report, "\"ok\":false") && strstr(report, "\"reason\":\"timeout\"") &&
          strstr(report, "\"unreached\":[\"top-left\",\"bottom-left\"]") && strstr(report, "id=mirrored") && strstr(report, "\"source\":\"mqtt\""),
          "the report names the failed line, the source and the corners not reached");
    CHECK(strstr(report, "\"reached\":[\"top-right\",\"bottom-right\"]") && strstr(report, "\"seconds\":30"),
          "and the corners that were reached, and how long it asked");
}

/* @req HW-134 */
static void test_no_deadline(void)
{
    printf("an ask with no deadline stays open for a day, then a key keeps it\n");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_KEYS, 1000, "42", 0);
    ask.deadline_ms = CONFIRM_NO_DEADLINE;
    confirm_ask_tick(&ask, 1000 + 86400000LL);
    CHECK(ask.state == CONFIRM_ASKING && confirm_seconds_left(&ask, 5000) == 0, "still asking, no countdown to show");
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_KEPT, "the answer is still taken");
}

static void test_restart_mid_confirm(void)
{
    printf("a restart while asking reverts at the next boot\n");
    reset();
    panel_config_t next = board("crashes");
    panel_settings_propose(&next, "page", false);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the first boot asks");
    screen_confirm_asking(CONFIRM_TOUCH);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT, "the second reverts without asking");
    CHECK(!strcmp(s_current.id, "confirmed-board") && !pending() && s_restarts == 1, "back on the confirmed one, restarting");
    const char *report = last_report();
    CHECK(strstr(report, "\"reason\":\"restarted\"") && strstr(report, "\"input\":\"touch\"") && !strstr(report, "unreached"),
          "reported restarted, with the input it was asked by");
    CHECK(screen_confirm_queued(NULL, NULL) == 1 && screen_confirm_boot() == CONFIRM_BOOT_NOTHING && screen_confirm_queued(NULL, NULL) == 1,
          "once: the boot after the revert reports nothing more");
    reset();
    panel_settings_propose(&next, "probe", false);
    screen_confirm_boot();
    screen_confirm_boot();
    CHECK(strstr(last_report(), "\"input\":\"none\""), "a boot that never reached the asking says input none");
}

static void test_live(void)
{
    printf("a live proposal (the settings sheet's rotation)\n");
    reset();
    panel_config_t turned = board("confirmed-board");
    turned.swap_xy = true;
    CHECK(panel_settings_propose(&turned, "settings", true) == ESP_OK && s_wakes == 1, "asks at once, without a boot");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT, "a restart before the verdict reverts it");
    CHECK(!s_current.swap_xy, "the unturned one is back");
}

static void test_second_proposal(void)
{
    printf("a second proposal while the first is on trial\n");
    reset();
    panel_config_t first = board("first"), second = board("second");
    panel_settings_propose(&first, "serial", false);
    panel_settings_propose(&second, "serial", false);
    CHECK(!strcmp(s_previous.id, "confirmed-board"), "the confirmed one stays the one to go back to");
    screen_confirm_boot();
    screen_confirm_boot();
    CHECK(!strcmp(s_current.id, "confirmed-board"), "a revert reaches past both");
}

/* @req HW-73. The setup page sends its line again when the answer to the first was lost: the restart that line asks for is no failed trial. */
static void test_same_line_on_trial(void)
{
    printf("the line on trial is sent again\n");
    reset();
    panel_config_t next = board("new-board");
    panel_settings_propose(&next, "page", false);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the first boot asks");
    CHECK(panel_settings_propose(&next, "serial", false) == ESP_OK && pending(), "sent again: still on trial");
    CHECK(source_is("page"), "under the source it began with, so a key press does not come to keep it");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && !strcmp(s_current.id, "new-board"), "its restart asks the glass, reverting nothing");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && !strcmp(s_current.id, "confirmed-board"),
          "nobody answers: the next restart brings the confirmed one back");
    CHECK(panel_settings_propose(&s_current, "serial", false) == ESP_OK && !pending(), "the confirmed one sent again needs no question");
}

static void test_no_previous(void)
{
    printf("nothing confirmed to go back to\n");
    reset();
    s_have_current = false;
    s_kept_any = false;
    panel_config_t first = board("first-install");
    panel_nvs_byte_set("setuprvt", "pend", 1);   /* as the page's NVS image writes it */
    panel_nvs_byte_set("setuprvt", "boots", 0);
    panel_nvs_text_set("setuprvt", "src", "page");
    panel_config_store(&first);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the page's install is on trial at its first boot");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(!s_have_current && !pending() && s_restarts == 1, "not confirmed: not set up, which drives no pin");
    CHECK(strstr(last_report(), "\"source\":\"page\"") && strstr(last_report(), "\"input\":\"keys\""), "and reported, from the page, by keys");
}

static void test_digits_and_keys(void)
{
    printf("a key, or the digits typed on the page\n");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_touch(&ask, 0, 0, &SQUARE, 0);
    CHECK(ask.state == CONFIRM_ASKING, "a keys board ignores a touch");
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_KEPT, "any key keeps it");
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "57", 0);
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_ASKING, "a digits board ignores a key");
    CHECK(!confirm_ask_digits(&ask, "75") && ask.state == CONFIRM_ASKING, "a wrong pair keeps asking");
    CHECK(confirm_ask_digits(&ask, "57") && ask.state == CONFIRM_KEPT, "the right pair keeps it");
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "57", 0);
    for (int _ = 0; _ < CONFIRM_DIGIT_TRIES; _++) {
        confirm_ask_digits(&ask, "00");
    }
    CHECK(ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_DIGITS, "three wrong pairs revert");
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "57", 0);   /* @req HW-106 */
    CHECK(confirm_ask_digits(&ask, "57") && ask.state == CONFIRM_KEPT && ask.input == CONFIRM_DIGITS,
          "a keys board takes the right code too, and is recorded as digits");
}

static void test_restore(void)
{
    printf("setup restore\n");
    reset();
    panel_config_t next = board("next");
    panel_settings_propose(&next, "serial", false);
    char id[32];
    CHECK(screen_confirm_restore(id, sizeof(id)) == ESP_OK && !pending() && !strcmp(id, "confirmed-board"),
          "on trial: cancels the proposal");
    CHECK(strstr(last_report(), "\"reason\":\"user\"") && strstr(last_report(), "id=next"),
          "\"nothing usable on screen\": reported as reverted by the person, the tried line named");
    CHECK(screen_confirm_restore(id, sizeof(id)) == ESP_OK && pending() && !strcmp(id, "next"),
          "not on trial: proposes the previous one, which the glass confirms too");
    reset();
    CHECK(screen_confirm_restore(id, sizeof(id)) == ESP_ERR_NOT_FOUND && !pending(), "nothing kept: refused, no trial left");
}

static void keep_trial(void)
{
    confirm_ask_t ask;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
}

/* @req HW-143
 * Only a change of a field that asks puts a configuration on trial; the rest is stored and kept. */
static void test_free_fields(void)
{
    printf("a field that cannot disable the panel\n");
    reset();
    panel_config_t with_battery = s_current;
    with_battery.battery[0] = 34;
    CHECK(panel_settings_propose(&with_battery, "mqtt", false) == ESP_OK && !pending() && s_current.battery[0] == 34 && s_wakes == 0,
          "a FREE change is stored with no trial");
    CHECK(!strcmp(s_previous.id, "confirmed-board") && s_previous.battery[0] == 0, "and the one it replaced is kept for restore");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && screen_confirm_queued(NULL, NULL) == 0, "the next boot asks nothing, nothing is reported");
    reset();
    s_free_field = true;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending() && s_wakes == 0 && s_restarts == 0,
          "a field the line gains, and does not ask for, moves no digest: nothing asked on the same firmware");
}

static void test_asking_fields(void)
{
    printf("a field that can\n");
    reset();
    panel_config_t narrower = s_current;
    narrower.width = 320;
    CHECK(panel_settings_propose(&narrower, "mqtt", false) == ESP_OK && pending(), "a changed CONFIRM field asks");
    reset();
    panel_config_t turned = s_current;
    turned.swap_xy = true;
    CHECK(panel_settings_propose(&turned, "settings", false) == ESP_OK && pending(), "so does a mirrored or swapped axis");
    reset();
    s_have_current = false;
    s_built_in = board("built-in");
    panel_config_t built_in = board("built-in");
    CHECK(panel_settings_propose(&built_in, "serial", false) == ESP_OK && pending(),
          "nothing stored: a first setup asks, even for the line built into the image");

    printf("a FREE change while a CONFIRM change is on trial\n");
    reset();
    panel_settings_propose(&narrower, "serial", false);
    screen_confirm_boot();
    panel_config_t with_battery = s_current;
    with_battery.battery[0] = 9;
    panel_settings_propose(&with_battery, "serial", false);
    CHECK(pending() && s_current.battery[0] == 9 && s_current.width == 320 && !strcmp(s_previous.id, "confirmed-board"),
          "the trial goes on with the new value, and the confirmed one is still the one to go back to");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && s_current.width == 480, "a restart still reverts it");
}

static void test_restore_across_fields(void)
{
    printf("setup restore over a FREE change, and over a CONFIRM one\n");
    char id[32];
    reset();
    panel_config_t with_battery = s_current;
    with_battery.battery[0] = 34;
    panel_settings_propose(&with_battery, "mqtt", false);
    CHECK(screen_confirm_restore(id, sizeof(id)) == ESP_OK && !pending() && s_current.battery[0] == 0 && !strcmp(id, "confirmed-board"),
          "restore across a FREE change goes back with no trial");
    reset();
    panel_config_t narrower = s_current;
    narrower.width = 320;
    panel_settings_propose(&narrower, "mqtt", false);
    keep_trial();
    CHECK(screen_confirm_restore(id, sizeof(id)) == ESP_OK && pending(), "across a CONFIRM change it asks, as before");
}

/* A kept board, a change from `source` on trial and its first boot; the ask the glass would draw with `input`. */
static confirm_ask_t asked_for(const char *source, confirm_input_t input)
{
    confirm_ask_t ask;
    reset();
    panel_config_t next = board("next-board");
    panel_settings_propose(&next, source, false);
    screen_confirm_boot();
    confirm_ask_begin(&ask, input, 0, "42", 0);
    return ask;
}

/* @req HW-144
 * After the first setup a key press keeps a change, and is reported as a button. */
static void test_button_keeps_later(void)
{
    static const char *const SOURCES[] = {"mqtt", "settings", "control", "serial", "restore"};
    printf("a key press keeps a later change\n");
    for (size_t source = 0; source < sizeof(SOURCES) / sizeof(SOURCES[0]); source++) {
        confirm_ask_t ask = asked_for(SOURCES[source], CONFIRM_TOUCH);
        confirm_ask_key(&ask);
        CHECK(ask.later && ask.state == CONFIRM_KEPT && ask.input == CONFIRM_BUTTON, SOURCES[source]);
    }
    confirm_ask_t ask = asked_for("mqtt", CONFIRM_TOUCH);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
    CHECK(!pending() && !strcmp(s_current.id, "next-board") && s_restarts == 0, "kept: trial over, no restart");
    CHECK(strstr(last_report(), "\"ok\":true") && strstr(last_report(), "\"input\":\"button\"") && strstr(last_report(), "\"source\":\"mqtt\""),
          "reported kept, as a button, from mqtt");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "and the next boot asks nothing");
    ask = asked_for("settings", CONFIRM_KEYS);
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_KEPT && ask.input == CONFIRM_BUTTON, "on a panel with keys only the key is a button too");
    ask = asked_for("mqtt", CONFIRM_DIGITS);
    CHECK(confirm_ask_digits(&ask, "42") && ask.input == CONFIRM_DIGITS, "the code typed on the page is still the code");
}

static void test_button_refused_first_setup(void)
{
    printf("the first setup is not kept by a bare key\n");
    confirm_ask_t ask = asked_for("page", CONFIRM_TOUCH);
    confirm_ask_key(&ask);
    CHECK(!ask.later && ask.state == CONFIRM_ASKING, "the page's install, even over a kept configuration");
    ask = asked_for("probe", CONFIRM_TOUCH);
    confirm_ask_key(&ask);
    CHECK(!ask.later && ask.state == CONFIRM_ASKING, "the probe's handover too");
    reset();
    s_current = board("handed-over");
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "42", 0);
    confirm_ask_key(&ask);
    CHECK(!ask.later && ask.state == CONFIRM_ASKING, "a probe or USB install");
    reset();
    panel_nvs_erase("setuprvt", "kept");
    panel_config_t first = board("first-line");
    panel_settings_propose(&first, "serial", false);
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "42", 0);
    confirm_ask_key(&ask);
    CHECK(!ask.later && ask.state == CONFIRM_ASKING, "a first line on a panel that never kept one");
    ask = asked_for("mqtt", CONFIRM_TOUCH);
    confirm_ask_fitting(&ask);
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_ASKING, "and a fit still needs its four taps");
    reset();
    s_current = board("keys-board");
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    CHECK(ask.state == CONFIRM_KEPT && ask.input == CONFIRM_KEYS, "a keys-only install keeps with a key, reported as keys as before");
}

static void test_queue(void)
{
    printf("the report queue\n");
    reset();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    for (int _ = 0; _ < CONFIRM_QUEUE_MAX; _++) {
        screen_confirm_verdict(&ask);
    }
    CHECK(screen_confirm_queued(NULL, NULL) == CONFIRM_QUEUE_MAX, "three wait");
    screen_confirm_verdict(&ask);
    CHECK(screen_confirm_queued(NULL, NULL) == CONFIRM_QUEUE_MAX, "a fourth drops the oldest");
    CHECK(strstr(last_report(), "\"dropped\":1"), "and the newest carries the count");
    for (int _ = 0; _ < CONFIRM_QUEUE_MAX; _++) {
        screen_confirm_verdict(&ask);
    }
    CHECK(strstr(last_report(), "\"dropped\":2"), "a dropped report's own count is passed on with it");
    char id[33];
    const char *at = strstr(last_report(), "\"id\":\"") + 6;
    memcpy(id, at, 32);
    id[32] = '\0';
    CHECK(screen_confirm_acknowledge(id) && screen_confirm_queued(NULL, NULL) == CONFIRM_QUEUE_MAX - 1, "an ack removes one");
    CHECK(!screen_confirm_acknowledge(id), "and only once");
    s_last[0] = '\0';
    screen_confirm_queued(keep_last, NULL);
    memcpy(id, strstr(s_last, "\"id\":\"") + 6, 32);
    screen_confirm_refused(id);
    CHECK(panel_nvs_count_get("screenq", "dropped") == 1, "a refusal is counted for the next report");
    screen_confirm_share(false);
    CHECK(screen_confirm_queued(NULL, NULL) == 0 && !screen_confirm_sharing(), "sharing off empties the queue");
    screen_confirm_verdict(&ask);
    CHECK(screen_confirm_queued(NULL, NULL) == 0, "and nothing is queued while it is off");
    screen_confirm_share(true);
    screen_confirm_verdict(&ask);
    CHECK(screen_confirm_queued(NULL, NULL) == 1, "on again, the next verdict is");
}

/* Decided before any test (the page's box, `setup share=0`), so neither verdict is reported. */
static void test_opted_out_before(void)
{
    printf("opted out before the test\n");
    reset();
    screen_confirm_share(false);
    panel_config_t next = board("next");
    panel_settings_propose(&next, "page", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(screen_confirm_queued(NULL, NULL) == 0 && s_restarts == 1, "a timed-out test is reverted and reports nothing");
    panel_settings_propose(&next, "page", false);
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
    CHECK(screen_confirm_queued(NULL, NULL) == 0, "a kept one reports nothing either");
    panel_settings_propose(&next, "page", false);
    screen_confirm_boot();
    screen_confirm_boot();
    CHECK(screen_confirm_queued(NULL, NULL) == 0, "nor a restart mid-test");
}

static void test_report_contents(void)
{
    printf("what a report carries\n");
    reset();
    panel_nvs_text_set("wifi", "ssid", "HomeNet-0042");
    panel_nvs_text_set("wifi", "pass", "hunter2-0042");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, 99999);
    screen_confirm_verdict(&ask);
    char body[2048];
    const char *record = "{\"t\":\"fp\",\"v\":1,\"src\":\"panel\",\"chip\":\"ESP32-S3\",\"pins\":\"0=H11\"}";
    CHECK(confirm_report_body(body, sizeof(body), last_report(), record, "panel") > 0, "the body a sender posts");
    CHECK(!strncmp(body, "{\"schema\":\"screen/1\",\"id\":\"", 27) && strstr(body, "\"record\":{\"t\":\"fp\"") &&
          strstr(body, "\"client\":{\"kind\":\"panel\"}}"), "screen/1, the record and the client");
    const char *forbidden[] = {"mac", "ssid", "pass", "HomeNet", "hunter2", "192.", "lab-", "disp/", "\"ip\""};
    for (size_t at = 0; at < sizeof(forbidden) / sizeof(forbidden[0]); at++) {
        char what[64];
        snprintf(what, sizeof(what), "no \"%s\" in it", forbidden[at]);
        CHECK(!strstr(body, forbidden[at]), what);
    }
    CHECK(confirm_report_body(body, sizeof(body), last_report(), NULL, "page") > 0 && strstr(body, "\"record\":null"),
          "no record yet: null");
    CHECK(confirm_report_body(body, 64, last_report(), record, "page") < 0, "a buffer too small refuses, never cuts");
    confirm_report_t report = {.id = "00", .config = "id=a\"b\\c", .source = "x\ny", .firmware = "v"};
    confirm_report_json(body, sizeof(body), &report, &ask);
    CHECK(strstr(body, "id=a?b?c") && strstr(body, "\"source\":\"x?y\""), "quotes, backslashes and control bytes never reach the JSON");
}

static void test_geometry(void)
{
    printf("corner targets\n");
    CHECK(confirm_target_pixels(165, 480, 320) == 65, "10 mm at 165 dpi, rounded up: 65 px");
    CHECK(confirm_target_pixels(188, 240, 240) == 60, "a 1.28\" round panel: a quarter of its side");
    confirm_geometry_t round = {.width = 240, .height = 240, .target = 60, .round = true};
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        int x, y;
        confirm_corner_box(&round, (confirm_corner_t) corner, &x, &y);
        long dx = x + 30 - 120, dy = y + 30 - 120, distance_squared = dx * dx + dy * dy;
        CHECK(dx != 0 && dy != 0 && distance_squared >= 80L * 80 && distance_squared <= 90L * 90,
              "a round panel's target sits on its diagonal at 72 % of the radius, inside the rim");
    }
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    CHECK(confirm_ask_touch(&ask, 240, 240, &SQUARE, 0) == -1 && ask.misses == 1, "the middle is a miss");
    CHECK(confirm_ask_target(&ask) == CONFIRM_BOTTOM_RIGHT, "a miss moves the target on: this order showed the top right first");
    CHECK(confirm_ask_touch(&ask, 479, 479, &SQUARE, 0) == CONFIRM_BOTTOM_RIGHT, "the shown target's last pixel counts");
    CHECK(confirm_ask_touch(&ask, 479, 479, &SQUARE, 0) == -1, "and once only: the next target is elsewhere");
    for (int _ = 0; _ < 4; _++) {
        confirm_ask_touch(&ask, 240, 240, &SQUARE, 0);
    }
    CHECK(ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_MISSES, "three misses fail the test");
}

/* What a touch controller wired with the wrong swap or mirror reports for a press at (x, y). */
static void transformed(int transform, const confirm_geometry_t *geometry, int x, int y, int *out_x, int *out_y)
{
    if (transform & 4) {
        int kept = x;
        x = y;
        y = kept;
    }
    *out_x = transform & 1 ? geometry->width - 1 - x : x;
    *out_y = transform & 2 ? geometry->height - 1 - y : y;
}

/* Every order of the targets, on a square, a wide and a round panel: only the identity passes; each of the seven wrong
 * swap and mirror combinations fails, because a single target shown at a time is not where the wrong touch lands. */
static void test_wrong_mappings_fail(void)
{
    printf("a touch wired wrong never passes\n");
    const confirm_geometry_t PANELS[] = {SQUARE, {.width = 480, .height = 320, .target = 65, .round = false},
                                         {.width = 240, .height = 240, .target = 60, .round = true}};
    for (size_t panel = 0; panel < sizeof(PANELS) / sizeof(PANELS[0]); panel++) {
        for (int transform = 0; transform < 8; transform++) {
            int kept = 0;
            for (uint32_t shuffle = 0; shuffle < 24; shuffle++) {
                confirm_ask_t ask;
                confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", shuffle);
                for (int tap = 0; tap < 12 && ask.state == CONFIRM_ASKING; tap++) {
                    int x, y, seen_x, seen_y;
                    confirm_corner_box(&PANELS[panel], confirm_ask_target(&ask), &x, &y);
                    transformed(transform, &PANELS[panel], x + PANELS[panel].target / 2, y + PANELS[panel].target / 2,
                                &seen_x, &seen_y);
                    confirm_ask_touch(&ask, seen_x, seen_y, &PANELS[panel], 0);
                }
                kept += ask.state == CONFIRM_KEPT;
            }
            char what[96];
            snprintf(what, sizeof(what), "%dx%d%s, swap %d mirror_x %d mirror_y %d: %s", PANELS[panel].width,
                     PANELS[panel].height, PANELS[panel].round ? " round" : "", transform >> 2 & 1, transform & 1,
                     transform >> 1 & 1, transform ? "fails in every order" : "passes in every order");
            CHECK(transform ? kept == 0 : kept == 24, what);
        }
    }
}

/* esp_lcd_touch's forward transform: mirror against the maxima, then swap. */
static void forward(int transform, int x_max, int y_max, int *x, int *y)
{
    *x = transform & 1 ? x_max - *x : *x;
    *y = transform & 2 ? y_max - *y : *y;
    if (transform & 4) {
        int kept = *x;
        *x = *y;
        *y = kept;
    }
}

static void test_raw_points(void)
{
    printf("raw and mapped points\n");
    for (int transform = 0; transform < 8; transform++) {
        bool undone = true;
        for (int raw_x = 0; raw_x <= 480; raw_x += 37) {
            for (int raw_y = 0; raw_y <= 320; raw_y += 29) {
                int x = raw_x, y = raw_y;
                forward(transform, 480, 320, &x, &y);
                confirm_touch_unmap(transform & 4, transform & 1, transform & 2, 480, 320, &x, &y);
                undone = undone && x == raw_x && y == raw_y;
            }
        }
        char what[64];
        snprintf(what, sizeof(what), "swap %d mirror_x %d mirror_y %d: raw is the mapped point undone", transform >> 2 & 1,
                 transform & 1, transform >> 1 & 1);
        CHECK(undone, what);
    }
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    for (int _ = 0; _ < CONFIRM_TOUCHES_MAX + 5; _++) {
        confirm_ask_touch(&ask, 1, 240, &SQUARE, 100);   /* a miss each, but the test fails at three: kept as asked */
        ask.state = CONFIRM_ASKING;
        confirm_ask_raw(&ask, 2, 3, 40);
        confirm_ask_release(&ask, 180);
    }
    CHECK(ask.touch_count == CONFIRM_TOUCHES_MAX && ask.touches_dropped == 5, "24 events kept, the rest counted");
    CHECK(ask.touches[0].raw_x == 2 && ask.touches[0].strength == 40 && ask.touches[0].down_ms == 100 && ask.touches[0].up_ms == 180,
          "each with its raw point, strength, down and up");
}

static void test_panel_id(void)
{
    printf("the panel id\n");
    reset();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    char first[33] = "", again[33] = "";
    CHECK(!panel_nvs_text_get("prefs", "pid", first, sizeof(first)), "a failed test draws no id");
    panel_config_t back = board("confirmed-board");
    panel_config_store(&back);   /* the failed one left the board not set up */
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
    screen_confirm_boot();   /* a reboot: NVS survives it */
    screen_confirm_verdict(&ask);
    CHECK(panel_nvs_text_get("prefs", "pid", first, sizeof(first)) && strlen(first) == 32 && strstr(last_report(), first),
          "the first kept configuration draws it, and it survives a reboot onto the next report");
    screen_confirm_share(false);
    screen_confirm_share(true);
    screen_confirm_verdict(&ask);
    CHECK(panel_nvs_text_get("prefs", "pid", again, sizeof(again)) && strcmp(first, again), "the opt-out erases it: a new one is drawn");
}

static int s_kept_calls, s_undone_calls;
static void kept_live(void) { s_kept_calls++; }
static void undone_live(void) { s_undone_calls++; }

static void test_live_try(void)
{
    printf("a live try (a rotation through HW-70's seam)\n");
    reset();
    panel_config_t turned = board("confirmed-board");
    turned.rotation = 90;
    CHECK(panel_settings_try(&turned, "settings", kept_live, undone_live) == ESP_OK && s_wakes == 1 && !pending(),
          "asks at once and stores nothing");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    touch_shown(&ask, 4);
    screen_confirm_verdict(&ask);
    CHECK(s_kept_calls == 1 && s_undone_calls == 0 && s_restarts == 0, "kept: committed, no restart");
    panel_settings_try(&turned, "settings", kept_live, undone_live);
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(s_undone_calls == 1 && s_restarts == 0 && strstr(last_report(), "\"reason\":\"timeout\""),
          "timed out: the last committed one back, live, and reported");
    panel_settings_try(&turned, "control", kept_live, undone_live);
    int before = screen_confirm_queued(NULL, NULL);
    screen_confirm_boot();
    screen_confirm_boot();
    CHECK(screen_confirm_queued(NULL, NULL) == before + 1 && strstr(last_report(), "\"reason\":\"restarted\"") &&
          strstr(last_report(), "\"source\":\"control\""), "a restart mid-try reverts it by itself, reported once");
}

static void test_digits_fallback(void)
{
    printf("picture right, touch wrong\n");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "31", 0);
    confirm_ask_touch(&ask, 240, 240, &SQUARE, 0);
    confirm_ask_switch_digits(&ask);
    CHECK(ask.input == CONFIRM_DIGITS && ask.state == CONFIRM_ASKING && ask.touch_count == 1, "the test goes on as digits, its press kept");
    CHECK(confirm_ask_digits(&ask, "31") && ask.state == CONFIRM_KEPT, "and the digits keep it");
}

static void test_bench(void)
{
    printf("a lab bench answers for the glass\n");
    reset();
    panel_config_t next = board("bench-line");
    panel_settings_propose(&next, "mqtt", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_bench(&ask);
    screen_confirm_verdict(&ask);
    CHECK(ask.state == CONFIRM_KEPT && !pending() && !strcmp(s_current.id, "bench-line"), "kept, the trial over");
    CHECK(screen_confirm_queued(NULL, NULL) == 0, "and not reported: a bench is no evidence");
}

/* @req HW-106 */
static void test_skipped(void)
{
    printf("the person keeps it unverified\n");
    reset();
    panel_config_t next = board("skip-line");
    panel_settings_propose(&next, "page", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "57", 0);
    confirm_ask_skip(&ask);
    screen_confirm_verdict(&ask);
    char source[16] = "";
    CHECK(ask.state == CONFIRM_KEPT && ask.input == CONFIRM_SKIPPED && !pending() && !strcmp(s_current.id, "skip-line"),
          "kept, the trial over");
    CHECK(panel_nvs_text_get("setuprvt", "ksrc", source, sizeof(source)) && !strcmp(source, "skipped"), "marked skipped");
    CHECK(screen_confirm_queued(NULL, NULL) == 0, "and not reported: nobody saw the glass");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "and not asked again at the next boot");
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "57", 0);
    ask.state = CONFIRM_REVERTED;
    confirm_ask_skip(&ask);
    CHECK(ask.state == CONFIRM_REVERTED, "a finished test cannot be skipped");
}

/* An install the panel was not told about: a configuration in NVS with no trial (the probe's handover, an older
 * image, a hand-made NVS image), or one built into the image. */
static void test_install(void)
{
    printf("the first boot after an install\n");
    reset();
    s_current = board("handed-over");   /* stored, no trial, never kept */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && pending() && s_wakes == 1, "a stored configuration no verdict kept is asked for");
    char source[16] = "";
    panel_nvs_text_get("setuprvt", "src", source, sizeof(source));
    CHECK(!strcmp(source, "install"), "on trial as an install");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    touch_shown(&ask, 4);
    screen_confirm_verdict(&ask);
    CHECK(!pending() && !strcmp(s_current.id, "handed-over") && s_restarts == 0, "kept by its four targets");
    CHECK(strstr(last_report(), "\"source\":\"install\"") != NULL, "and reported as an install");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && screen_confirm_boot() == CONFIRM_BOOT_NOTHING,
          "later boots ask nothing");
    s_current.width = 320;   /* written again without a proposal: another configuration */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "until the configuration changes");

    printf("an install by keys, and one by digits\n");
    reset();
    s_current = board("keys-board");
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
    CHECK(!pending() && screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "a key keeps a board without touch, for good");
    s_current = board("digits-board");
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "64", 0);
    confirm_ask_digits(&ask, "64");
    screen_confirm_verdict(&ask);
    CHECK(!pending() && screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "the page's digits keep one with neither");
}

/* An existing board updated over the air: the image before this one kept no digest. */
static void old_board(const char *id)
{
    reset();
    fake_nvs_reset();
    s_current = board(id);
    s_updated = true;
}

static void test_grandfathered(void)
{
    printf("an update over the air, and installs\n");
    old_board("in-a-wall");
    char source[16] = "";
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending() && s_wakes == 0,
          "an existing board that updates over the air is not tested");
    CHECK(panel_nvs_text_get("setuprvt", "ksrc", source, sizeof(source)) && !strcmp(source, "grandfathered") &&
          digest_is("kept", &s_current), "its configuration is kept, as grandfathered");
    s_updated = false;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "and later boots ask nothing");

    s_current.width = 320;   /* an update that brings another configuration */
    s_updated = true;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "an update that changes the configuration is tested");

    old_board("first-flash");
    panel_nvs_byte_set("setuprvt", "fresh", 1);   /* as the probe writes it before booting the panel */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && panel_nvs_byte_get("setuprvt", "fresh", 0) == 0,
          "the probe's handover (the first flash) is an install: tested, the marker read once");

    old_board("usb-flash");
    s_updated = false;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "a flash with no probation (esptool, a hand-made NVS image) is tested");

    old_board("page-install");
    panel_nvs_byte_set("setuprvt", "pend", 1);   /* the page's NVS image */
    panel_nvs_text_set("setuprvt", "src", "page");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the page's install is tested, on probation or not");

    old_board("refused-one");
    digest_note("kept", &s_previous);   /* a digest of another: this image has kept before */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "an image that kept a digest before grandfathers nothing");
}

static void test_carry(void)
{
    printf("a change the panel makes itself\n");
    reset();
    panel_config_t before = s_current;
    s_current.width = 400;   /* as an e-paper strike's fallback rewrites a key */
    screen_confirm_carry(&before);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "to a kept configuration: still kept, not asked for");
    reset();
    before = s_current = board("never-kept");
    s_current.width = 400;
    screen_confirm_carry(&before);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "to one nobody kept: asked for as before");
}

static void test_install_reverted(void)
{
    printf("an install nobody confirms\n");
    reset();
    s_previous = board("never-kept");   /* panelprev from a setup line no verdict kept */
    s_have_previous = s_kept_any = true;
    s_current = board("unseen");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "asked for");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(!s_have_current && s_restarts == 1, "timed out: not set up, not the panelprev nobody kept");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "and not set up asks nothing");

    reset();
    s_previous = s_current;   /* the kept one, as a setup line left it */
    s_have_previous = s_kept_any = true;
    s_current = board("unseen");
    screen_confirm_boot();
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && !strcmp(s_current.id, "confirmed-board"),
          "a restart mid-test goes back to the panelprev a verdict kept");

    reset();
    s_have_current = false;
    s_built_in = board("built-in");   /* the P4's one board */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "a configuration built into the image is asked for");
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 1 && screen_confirm_boot() == CONFIRM_BOOT_NOTHING,
          "reverted, it comes back by itself and is not asked for at every boot");
    s_built_in.width = 1024;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "an image with another built-in one asks again");

    reset();
    s_have_current = false;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending(), "not set up: nothing to ask for");
}

/* @req OTA-16. A firmware that adds a setup field is not a new install for a configuration a verdict kept. */
static void test_update_keeps_kept(void)
{
    printf("an update over the air of a kept configuration\n");
    reset();
    s_firmware = "0.1.3+3be6166c.a955178";
    s_new_field = true;
    s_updated = true;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending() && s_wakes == 0 && s_restarts == 0,
          "straight to run, nothing asked, no restart");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending(), "and the next boot has nothing to carry");

    reset();
    s_firmware = "0.1.3+3be6166c.a955178";
    s_new_field = true;
    s_current.sig[0] = 5;   /* what the configuration says changed, behind the update's back */
    s_firmware = "0.9.0+launcher.abc1234";
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "a changed pin on the same firmware asks");

    reset();
    s_new_field = true;
    s_firmware = "0.1.3+3be6166c.a955178";
    panel_nvs_byte_set("setuprvt", "fresh", 1);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "a probe or USB install of another firmware still asks");

    reset();
    s_firmware = "0.1.3+3be6166c.a955178";
    s_new_field = true;
    s_current = board("another-board");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "so does another board's configuration");

    reset();
    s_new_field = true;
    panel_nvs_byte_set("setuprvt", "pend", 1);
    panel_nvs_text_set("setuprvt", "src", "page");
    s_firmware = "0.1.3+3be6166c.a955178";
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && pending(), "a trial pending across the update is still asked");

    reset();
    s_firmware = "0.1.3+3be6166c.a955178";
    s_new_field = true;
    panel_nvs_erase("setuprvt", "kfw");   /* an image from before the firmware was recorded */
    panel_nvs_erase("setuprvt", "kid");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending(), "and so does one whose older image recorded neither");
}

/* @req HW-141. A revert with nothing kept to go back to leaves a kept board's configuration in use. */
static void test_revert_keeps_board(void)
{
    printf("a trial reverted with no previous configuration\n");
    reset();
    s_current.width = 400;   /* stored without a verdict, same board */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "asked for");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && s_have_current && s_current.width == 400 && s_restarts == 1,
          "a restart reverts: the stored configuration stays in use");
    CHECK(strstr(last_report(), "\"reason\":\"restarted\"") != NULL, "and the revert is reported");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !pending() && s_have_current, "it is not asked again");

    reset();
    s_current.width = 400;
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(s_have_current && !strcmp(s_current.id, "confirmed-board"), "so does a timeout");
}

/* What a resistive panel with calibration `truth` reads where the glass shows a target (no mirror, no swap). */
static void resistive_taps(confirm_ask_t *ask, const int truth[5], int noise)
{
    for (int _ = 0; _ < 4; _++) {
        int x, y;
        confirm_corner_box(&SQUARE, confirm_ask_target(ask), &x, &y);
        x += SQUARE.target / 2;
        y += SQUARE.target / 2;
        confirm_ask_touch(ask, 3, 470, &SQUARE, 0);   /* unfitted, the mapped point lands anywhere */
        confirm_ask_raw(ask, truth[0] + (truth[1] - truth[0]) * x / 479 + noise, truth[2] + (truth[3] - truth[2]) * y / 479 - noise, -1);
        noise = -noise;
    }
}

/* @req HW-280 */
static void test_fit_handed_on(void)
{
    printf("a fit that came with the setup\n");
    const int truth[5] = {3800, 300, 250, 3700, 0}, numbers[5] = {3700, 310, 260, 3600, 0};
    panel_config_t resistive = board("cyd");
    snprintf(resistive.touch_controller, sizeof(resistive.touch_controller), "XPT2046");
    CHECK(!confirm_may_refit(&resistive), "one without a tcal is fitted at once");
    memcpy(resistive.touch_calibration, truth, sizeof(truth));
    confirm_ask_t ask;

    reset();
    s_current = resistive;
    screen_confirm_boot();
    CHECK(confirm_may_refit(&s_current), "a first setup's own tcal may be fitted afresh");
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_refits(&ask);
    for (int tap = 0; tap < CONFIRM_CORNERS; tap++) {
        int x, y;
        confirm_corner_box(&SQUARE, confirm_ask_target(&ask), &x, &y);
        confirm_ask_touch(&ask, x + 5, y + 5, &SQUARE, 0);
    }
    CHECK(ask.state == CONFIRM_KEPT && !ask.fitting, "four hits keep it: no second calibration");
    screen_confirm_verdict(&ask);
    CHECK(!pending() && !memcmp(s_current.touch_calibration, truth, sizeof(truth)), "and the tcal stays as it came");

    reset();
    s_current = resistive;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_refits(&ask);
    for (int press = 0; press < CONFIRM_MISSES; press++) {
        CHECK(!ask.fitting && ask.state == CONFIRM_ASKING, "it is hit-tested, not fitted a second time");
        confirm_ask_touch(&ask, 240, 240, &SQUARE, 20000);
        confirm_ask_raw(&ask, 2000, 2000, -1);
    }
    CHECK(ask.state == CONFIRM_ASKING && ask.fitting && !ask.reached && confirm_seconds_left(&ask, 20000) == CONFIRM_SECONDS,
          "three misses ask the four taps, with the whole time, and revert nothing");
    confirm_ask_t paper;
    confirm_ask_begin(&paper, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_refits(&paper);
    paper.deadline_ms = CONFIRM_NO_DEADLINE;
    for (int press = 0; press < CONFIRM_MISSES; press++) {
        confirm_ask_touch(&paper, 240, 240, &SQUARE, 20000);
    }
    CHECK(paper.fitting && paper.deadline_ms == CONFIRM_NO_DEADLINE, "e-paper, which waits for its owner, still does after three misses");
    int x[4], y[4], raw_x[4], raw_y[4];
    resistive_taps(&ask, truth, 8);
    CHECK(confirm_ask_taps(&ask, x, y, raw_x, raw_y) && raw_x[0] != 2000 && raw_y[3] != 2000, "the misses are none of the four taps");
    confirm_ask_fitted(&ask, numbers);
    screen_confirm_verdict(&ask);
    CHECK(!pending() && s_restarts == 0 && !memcmp(s_current.touch_calibration, numbers, sizeof(numbers)), "the panel's own fit replaces the bad one");

    panel_settings_try(&s_current, "touch", kept_live, undone_live);
    CHECK(!confirm_may_refit(&s_current), "a live change that misses is undone, not fitted");
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_skip(&ask);
    screen_confirm_verdict(&ask);
}

static void test_fitted_by_the_test(void)
{
    printf("a resistive panel fitted by its first test\n");
    reset();
    panel_config_t resistive = board("cyd");
    snprintf(resistive.touch_controller, sizeof(resistive.touch_controller), "XPT2046");
    CHECK(confirm_needs_fit(&resistive), "an XPT2046 without tcal needs a fit");
    resistive.touch_calibration[0] = 3800;
    CHECK(confirm_needs_fit(&resistive), "so does one whose tcal is no fit");
    const int truth[5] = {3800, 300, 250, 3700, 0};
    memcpy(resistive.touch_calibration, truth, sizeof(truth));
    CHECK(!confirm_needs_fit(&resistive), "one with a usable tcal is hit-tested as any board");
    panel_config_t capacitive = board("gt911");
    snprintf(capacitive.touch_controller, sizeof(capacitive.touch_controller), "GT911");
    CHECK(!confirm_needs_fit(&capacitive), "a capacitive one never is");

    memset(resistive.touch_calibration, -1, sizeof(resistive.touch_calibration));
    s_current = resistive;
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_fitting(&ask);
    int x[4], y[4], raw_x[4], raw_y[4];
    resistive_taps(&ask, truth, 8);
    CHECK(ask.state == CONFIRM_ASKING && ask.misses == 0 && ask.reached == CONFIRM_ALL_CORNERS,
          "each press while a target is shown is that corner's tap, wherever it maps");
    CHECK(confirm_ask_taps(&ask, x, y, raw_x, raw_y) && x[0] == 480 - 37 && y[0] == 37,
          "the four taps come out with the point each target was shown at");
    xpt_cal_t fit;
    CHECK(xpt2046_fit_shown(x, y, raw_x, raw_y, 4, false, false, false, 480, 480, &fit) && abs(fit.x0 - 3800) < 40 &&
          abs(fit.y1 - 3700) < 40 && fit.swap == 0, "and fit the glass");
    const int numbers[5] = {fit.x0, fit.x1, fit.y0, fit.y1, fit.swap};
    confirm_ask_fitted(&ask, numbers);
    screen_confirm_verdict(&ask);
    CHECK(!pending() && s_current.touch_calibration[0] == fit.x0 && s_current.touch_calibration[4] == 0,
          "kept, the fit is stored with the configuration as its tcal");
    char calibration_text[48];
    snprintf(calibration_text, sizeof(calibration_text), "tcal=%d,%d,%d,%d,0", fit.x0, fit.x1, fit.y0, fit.y1);
    CHECK(strstr(last_report(), calibration_text) != NULL, "and the report's line carries it");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING, "the next boot asks nothing: tested, with its fit");

    reset();
    s_current = resistive;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_fitting(&ask);
    resistive_taps(&ask, truth, 8);
    confirm_ask_fitted(&ask, NULL);
    CHECK(ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_CALIBRATION, "four taps that do not fit revert it");
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 1 && strstr(last_report(), "\"reason\":\"calibration\"") != NULL, "reported, reason calibration");

    printf("a fit made during a live rotation\n");
    reset();
    s_current = resistive;
    digest_note("kept", &s_current);
    panel_config_t turned = s_current;
    turned.rotation = 90;
    panel_settings_try(&turned, "settings", kept_live, undone_live);
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_fitting(&ask);
    resistive_taps(&ask, truth, 8);
    confirm_ask_fitted(&ask, numbers);
    screen_confirm_verdict(&ask);
    CHECK(s_current.touch_calibration[0] == fit.x0 && screen_confirm_boot() == CONFIRM_BOOT_NOTHING,
          "kept: its fit is stored as well, and the next boot asks nothing");

    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "12", 0);
    confirm_ask_fitting(&ask);
    confirm_ask_switch_digits(&ask);
    confirm_ask_digits(&ask, "12");
    CHECK(ask.state == CONFIRM_KEPT && !ask.fitting, "switched to digits, nothing is fitted");
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_fitting(&ask);
    CHECK(!ask.fitting, "and a keys test has nothing to fit");
}

/* ---- @req HW-191: the touch setting the taps give --------------------------------------------------------------- */

/* The controller's reading is board_io_touch_read(): the oracle swaps in wrong ones to be seen to fail. */
typedef enum { READ_AS_BUILT, READ_IGNORING_THE_ROTATION, READ_KEYS_AFTER_THE_TURN } read_rule_t;
static read_rule_t s_rule;

void board_io_touch_read(board_io_flip_t wiring, board_io_flip_t flipped, int mount, int degrees, int width, int height, int *x, int *y)
{
    if (s_rule == READ_KEYS_AFTER_THE_TURN) {
        board_io_flip_t turned = board_io_flip_turned(wiring, mount - degrees);
        board_io_flip_t after = {turned.swap_xy != flipped.swap_xy, turned.mirror_x != flipped.mirror_x, turned.mirror_y != flipped.mirror_y};
        real_touch_read(after, (board_io_flip_t) {false, false, false}, degrees, degrees, width, height, x, y);
        return;
    }
    real_touch_read(wiring, flipped, mount, s_rule == READ_IGNORING_THE_ROTATION ? mount : degrees, width, height, x, y);
}

typedef struct {
    int width, height;
} glass_t;

static board_io_area_t pixel(int x, int y)
{
    return (board_io_area_t) {x, y, x, y};
}

/* test_board_io_orient.c's glass: the picture's pixel under a glass pixel, at `mount`. */
static board_io_area_t under_glass(int x, int y, int mount, int width, int height)
{
    switch (mount) {
    case 90:
        return pixel(y, width - 1 - x);
    case 180:
        return pixel(width - 1 - x, height - 1 - y);
    case 270:
        return pixel(height - 1 - y, x);
    default:
        return pixel(x, y);
    }
}

static board_io_flip_t flip_of(unsigned bits)
{
    return (board_io_flip_t) {(bits & 4) != 0, (bits & 2) != 0, (bits & 1) != 0};
}

typedef struct {
    glass_t glass;
    int mount, shown;
    board_io_flip_t wiring;
    int frame;   /* forward()'s bits: how the controller's frame differs from the picture at `mount` */
} unit_t;

static const int DEGREES[4] = {0, 90, 180, 270};

static confirm_geometry_t shown_geometry(const unit_t *unit)
{
    int width = unit->shown % 180 ? unit->glass.height : unit->glass.width, height = unit->shown % 180 ? unit->glass.width : unit->glass.height;
    return (confirm_geometry_t) {.width = width, .height = height, .target = (width < height ? width : height) / 6, .rotation = unit->shown};
}

/* The point the controller reports for a finger on the shown picture's pixel (x, y). */
static void controller_point(const unit_t *unit, int x, int y, int *raw_x, int *raw_y)
{
    board_io_area_t on_glass = board_io_area_turned(pixel(x, y), unit->shown, unit->glass.width, unit->glass.height);
    board_io_area_t under = under_glass(on_glass.x1, on_glass.y1, unit->mount, unit->glass.width, unit->glass.height);
    *raw_x = under.x1;
    *raw_y = under.y1;
    forward(unit->frame, unit->mount % 180 ? unit->glass.height : unit->glass.width, unit->mount % 180 ? unit->glass.width : unit->glass.height, raw_x,
            raw_y);
}

static void touch_middle(const confirm_geometry_t *geometry, confirm_corner_t corner, int *x, int *y)
{
    confirm_corner_box(geometry, corner, x, y);
    *x += geometry->target / 2;
    *y += geometry->target / 2;
}

/* The one setting of the keys that reads the middle of every target as the pixel under the finger; -1 none, -2 several. */
static int true_setting(const unit_t *unit)
{
    confirm_geometry_t geometry = shown_geometry(unit);
    int found = -1;
    for (unsigned setting = 0; setting < 8; setting++) {
        bool lands = true;
        for (confirm_corner_t corner = 0; corner < CONFIRM_CORNERS; corner++) {
            int want_x, want_y, x, y;
            touch_middle(&geometry, corner, &want_x, &want_y);
            controller_point(unit, want_x, want_y, &x, &y);
            real_touch_read(unit->wiring, flip_of(setting), unit->mount, unit->shown, unit->glass.width, unit->glass.height, &x, &y);
            lands = lands && abs(x - want_x) <= 1 && abs(y - want_y) <= 1;   /* esp_lcd_touch mirrors against the maximum itself: a pixel off */
        }
        if (lands) {
            found = found == -1 ? (int) setting : -2;
        }
    }
    return found;
}

static int s_unmap_faults;

/* A person touching the middle of each target shown, on a panel whose keys hold `held`, until the test ends or `presses` are made;
 * the raw point kept is the one the touch task recovers from what the picture read. */
static void tap_through(const unit_t *unit, unsigned held, uint32_t shuffle, int presses, confirm_ask_t *ask)
{
    confirm_geometry_t geometry = shown_geometry(unit);
    board_io_flip_t keys = flip_of(held), touch = board_io_touch_flip(unit->wiring, keys, unit->mount, unit->shown);
    bool across = board_io_touch_across(unit->wiring.swap_xy != keys.swap_xy, unit->mount);
    int x_max = across ? unit->glass.height : unit->glass.width, y_max = across ? unit->glass.width : unit->glass.height;
    confirm_ask_begin(ask, CONFIRM_TOUCH, 0, "", shuffle);
    for (int press = 0; press < presses && ask->state == CONFIRM_ASKING; press++) {
        int want_x, want_y, raw_x, raw_y;
        touch_middle(&geometry, confirm_ask_target(ask), &want_x, &want_y);
        controller_point(unit, want_x, want_y, &raw_x, &raw_y);
        int x = raw_x, y = raw_y;
        real_touch_read(unit->wiring, keys, unit->mount, unit->shown, unit->glass.width, unit->glass.height, &x, &y);
        confirm_ask_touch(ask, x, y, &geometry, press);
        confirm_touch_unmap(touch.swap_xy, touch.mirror_x, touch.mirror_y, x_max, y_max, &x, &y);
        s_unmap_faults += x != raw_x || y != raw_y;
        confirm_ask_raw(ask, x, y, -1);
    }
}

static panel_config_t config_of(const unit_t *unit, unsigned keys)
{
    panel_config_t config = board("unit");
    config.width = unit->glass.width;
    config.height = unit->glass.height;
    config.swap_xy = unit->wiring.swap_xy;
    config.mirror_x = unit->wiring.mirror_x;
    config.mirror_y = unit->wiring.mirror_y;
    config.rotation_mount = unit->mount;
    config.touch_swap_axes = (keys & 4) != 0;
    config.touch_mirror_x = (keys & 2) != 0;
    config.touch_mirror_y = (keys & 1) != 0;
    snprintf(config.touch_controller, sizeof(config.touch_controller), "GT911");
    return config;
}

typedef struct {
    int kept, right, ambiguous, wrong, skipped, faults;
} tally_t;

/* Every controller frame, mounting, shown rotation, picture wiring and setting in force, three orders of the targets. */
static tally_t sweep(glass_t glass, read_rule_t rule)
{
    tally_t tally = {0};
    s_unmap_faults = 0;
    for (int mount_index = 0; mount_index < 4; mount_index++) {
        for (int shown_index = 0; shown_index < 4; shown_index++) {
            for (unsigned wiring = 0; wiring < 8; wiring++) {
                for (int frame = 0; frame < 8; frame++) {
                    unit_t unit = {glass, DEGREES[mount_index], DEGREES[shown_index], flip_of(wiring), frame};
                    s_rule = READ_AS_BUILT;
                    int truth = true_setting(&unit);
                    for (unsigned held = 0; held < 8 && truth >= 0; held++) {
                        for (uint32_t shuffle = 0; shuffle < 24; shuffle += 9) {
                            confirm_ask_t ask;
                            tap_through(&unit, held, shuffle, 16, &ask);
                            panel_config_t config = config_of(&unit, held);
                            unsigned setting = 99;
                            s_rule = rule;
                            bool one = ask.state == CONFIRM_REVERTED && confirm_ask_solve_touch(&ask, &config, &setting);
                            s_rule = READ_AS_BUILT;
                            tally.faults += (ask.state == CONFIRM_KEPT) != (held == (unsigned) truth);
                            tally.kept += ask.state == CONFIRM_KEPT;
                            tally.right += one && setting == (unsigned) truth;
                            tally.wrong += one && setting != (unsigned) truth;
                            tally.ambiguous += ask.state == CONFIRM_REVERTED && !one;
                        }
                    }
                    tally.skipped += truth < 0;
                }
            }
        }
    }
    tally.faults += s_unmap_faults;
    return tally;
}

static void test_touch_derivation(void)
{
    printf("the touch setting the taps give\n");
    const glass_t tab5 = {720, 1280}, wide = {480, 320}, square = {480, 480};
    const glass_t glasses[] = {tab5, wide, square};
    const char *const names[] = {"720x1280", "480x320", "480x480"};
    tally_t built[3];
    for (int glass = 0; glass < 3; glass++) {
        built[glass] = sweep(glasses[glass], READ_AS_BUILT);
        printf("  %s: %d kept, %d derived, %d ambiguous, %d wrong, %d without one true setting\n", names[glass], built[glass].kept,
               built[glass].right, built[glass].ambiguous, built[glass].wrong, built[glass].skipped);
        CHECK(built[glass].wrong == 0 && built[glass].faults == 0 && built[glass].skipped == 0,
              "never another setting than the one that lands the taps; kept exactly when in force; the unmap recovers the point");
        CHECK(built[glass].right > 0, "and some misses are told apart");
    }
    CHECK(built[0].ambiguous == 0 && built[1].ambiguous == 0 && built[2].ambiguous == 0, "every failed test derives: a miss shows another corner, so three misses are not one point");
    tally_t ignoring = sweep(tab5, READ_IGNORING_THE_ROTATION), after = sweep(tab5, READ_KEYS_AFTER_THE_TURN);
    CHECK(ignoring.wrong > 0 || ignoring.right < built[0].right, "a reading that ignores the shown rotation must fail the oracle");
    CHECK(after.wrong > 0 || after.right < built[0].right, "keys applied after the turn must fail the oracle");
}

/* Raw points a Tab5 reported for the corners of its landscape picture (top left, top right, bottom right, bottom left), and a failed trial's three presses on one. */
static void test_recorded_tab5(void)
{
    printf("a Tab5's recorded presses\n");
    static const int RAW[CONFIRM_CORNERS][2] = {{654, 74}, {664, 1240}, {99, 1218}, {69, 54}}, ONE_CORNER[3][2] = {{47, 60}, {50, 86}, {50, 86}};
    panel_config_t config = board("tab5");
    config.width = 720;
    config.height = 1280;
    config.rotation_mount = 90;
    confirm_ask_t ask;
    memset(&ask, 0, sizeof(ask));
    ask.geometry = (confirm_geometry_t) {.width = 1280, .height = 720, .target = 116, .rotation = 90};
    for (int press = 0; press < 3; press++) {
        ask.touches[ask.touch_count++] = (confirm_touch_t) {.raw_x = (int16_t) ONE_CORNER[press][0], .raw_y = (int16_t) ONE_CORNER[press][1], .shown = CONFIRM_BOTTOM_LEFT};
    }
    unsigned setting = 99, fits = 0;
    for (unsigned candidate = 0; candidate < 8; candidate++) {
        fits += setting_lands(&ask, &config, candidate);
    }
    CHECK(fits == 2 && !confirm_ask_solve_touch(&ask, &config, &setting), "three presses on one corner fit two settings: no derivation, the test reverts as before");
    for (int left_out = 0; left_out < CONFIRM_CORNERS; left_out++) {
        ask.touch_count = 0;
        for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
            if (corner != left_out) {
                ask.touches[ask.touch_count++] = (confirm_touch_t) {.raw_x = (int16_t) RAW[corner][0], .raw_y = (int16_t) RAW[corner][1], .shown = (uint8_t) corner};
            }
        }
        CHECK(confirm_ask_solve_touch(&ask, &config, &setting) && setting == 6, "three presses on three different corners fit one setting, swap and mirror x");
    }
}

static unit_t tab5_unit(void)
{
    return (unit_t) {{720, 1280}, 90, 90, {false, false, false}, 6};   /* a controller reporting the glass's own portrait frame under a landscape mount */
}

static void keys_of(const panel_config_t *config, unsigned *keys)
{
    *keys = (config->touch_swap_axes ? 4u : 0) | (config->touch_mirror_x ? 2u : 0) | (config->touch_mirror_y ? 1u : 0);
}

static bool source_is(const char *want)
{
    char source[16] = "";
    panel_nvs_text_get("setuprvt", "src", source, sizeof(source));
    return !strcmp(source, want);
}

/* An install whose touch reads wrong: the first boot's trial, its taps all misses. */
static void install_with_wrong_touch(const unit_t *unit, confirm_ask_t *ask)
{
    reset();
    s_current = config_of(unit, 0);
    screen_confirm_boot();
    tap_through(unit, 0, 0, 16, ask);
}

static void test_derived_trial(void)
{
    printf("three misses work the touch out, once\n");
    unit_t unit = tab5_unit();
    int truth = true_setting(&unit);
    confirm_ask_t ask;
    install_with_wrong_touch(&unit, &ask);
    CHECK(truth == 6 && ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_MISSES, "a touch that reads wrong misses three times; swap and mirror x set it right");
    screen_confirm_verdict(&ask);
    unsigned keys = 99;
    keys_of(&s_current, &keys);
    CHECK(s_restarts == 1 && pending() && source_is("derived") && s_have_current && keys == (unsigned) truth,
          "the setting that lands them is stored on trial as derived, and the panel restarts into it");
    CHECK(strstr(last_report(), "\"reason\":\"misses\"") && strstr(last_report(), "\"source\":\"install\""), "the failed first test is reported as it was");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the next boot asks again");
    tap_through(&unit, (unsigned) truth, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    CHECK(ask.state == CONFIRM_KEPT && !pending() && s_restarts == 1 && digest_is("kept", &s_current), "four hits keep it");
    CHECK(strstr(last_report(), "\"ok\":true") && strstr(last_report(), "\"source\":\"derived\""), "and the kept test is reported as derived");

    install_with_wrong_touch(&unit, &ask);
    screen_confirm_verdict(&ask);
    screen_confirm_boot();
    tap_through(&unit, 0, 0, 16, &ask);   /* the derived setting did not help either */
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 2 && !pending() && !s_have_current && digest_is("refused", &s_previous),
          "a derived test that fails reverts as an install does: never derived twice, and not asked at every boot");
}

static void test_derived_try(void)
{
    printf("a touch test of the configuration in force\n");
    unit_t unit = tab5_unit();
    confirm_ask_t ask;
    reset();
    s_current = config_of(&unit, 0);
    digest_note("kept", &s_current);
    panel_settings_try(&s_current, "touch", kept_live, undone_live);
    s_undone_calls = 0;
    tap_through(&unit, 0, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    unsigned keys = 99, was = 99;
    keys_of(&s_current, &keys);
    keys_of(&s_previous, &was);
    CHECK(s_undone_calls == 1 && s_restarts == 1 && pending() && source_is("derived") && keys == 6 && was == 0,
          "three misses store the derived setting on trial, the configuration in force kept to go back to");
    CHECK(strstr(last_report(), "\"source\":\"touch\"") && strstr(last_report(), "\"reason\":\"misses\""), "the test itself is reported");
    screen_confirm_boot();
    tap_through(&unit, 0, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    keys_of(&s_current, &keys);
    CHECK(s_restarts == 2 && !pending() && keys == 0, "a derived setting that fails puts the configuration in force back");

    reset();
    s_current = config_of(&unit, 0);
    digest_note("kept", &s_current);
    panel_settings_try(&s_current, "touch", kept_live, undone_live);
    tap_through(&unit, 6, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    CHECK(ask.state == CONFIRM_KEPT && s_restarts == 0 && !pending(), "four hits change nothing");

    reset();
    s_current = config_of(&unit, 0);
    digest_note("kept", &s_current);
    panel_settings_try(&s_current, "settings", kept_live, undone_live);
    tap_through(&unit, 0, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 0 && !pending(), "a rotation's test that misses is undone and never derives");
}

static void test_derivation_refused(void)
{
    printf("no derivation without one setting\n");
    unit_t unit = tab5_unit();
    confirm_ask_t ask;
    install_with_wrong_touch(&unit, &ask);
    ask.touches[1].raw_x = -1;
    unsigned setting = 99;
    CHECK(!confirm_ask_solve_touch(&ask, &s_current, &setting) && setting == 99, "a press with no raw point lands nowhere, so no setting");
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 1 && !pending() && !s_have_current, "and the test reverts as before");

    unit_t square = {{480, 480}, 0, 0, {false, false, false}, 0};
    panel_config_t config = config_of(&square, 0);
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    ask.geometry = shown_geometry(&square);
    for (int press = 0; press < 3; press++) {
        ask.touches[ask.touch_count++] = (confirm_touch_t) {.raw_x = 30, .raw_y = 40, .shown = CONFIRM_TOP_LEFT};
    }
    CHECK(!confirm_ask_solve_touch(&ask, &config, &setting), "one corner thrice on a square panel cannot tell a swap from none: no setting");
    ask.touch_count = 0;
    CHECK(!confirm_ask_solve_touch(&ask, &config, &setting), "no press, no setting");

    install_with_wrong_touch(&unit, &ask);
    s_store_fails = true;
    screen_confirm_verdict(&ask);
    panel_config_t as_installed = config_of(&unit, 0);
    CHECK(s_restarts == 1 && !pending() && digest_is("refused", &as_installed),
          "a derived setting NVS cannot store reverts the install that ran, and refuses that configuration, not the derived one");

    unit = tab5_unit();
    reset();
    s_current = config_of(&unit, 0);
    snprintf(s_current.touch_controller, sizeof(s_current.touch_controller), "XPT2046");
    screen_confirm_boot();
    tap_through(&unit, 0, 0, 16, &ask);
    screen_confirm_verdict(&ask);
    CHECK(s_restarts == 1 && !pending() && !s_have_current, "a resistive touch reports ADC counts: never derived from");
}

static void test_unmap_wraps(void)
{
    printf("a mirror past its maximum\n");
    int x = 700, y = 10;
    forward(1, 480, 320, &x, &y);
    x &= 0xffff;
    confirm_touch_unmap(false, true, false, 480, 320, &x, &y);
    CHECK(x == 700 && y == 10, "esp_lcd_touch's 16-bit wrap is undone: the controller's point is 700, not minus 65,000");
}


/* ---- the install's confirmation is final (HW-195, OTA-19, HW-196) ---------------------------------------------- */

/* tools/mksite.py's install: NVS erased, the configuration and its trial (source page) written, nothing kept before. */
static void page_install(const char *id)
{
    fake_nvs_reset();
    s_keep = s_undo = NULL;
    s_current = board(id);
    s_have_current = true;
    s_have_previous = s_kept_any = false;
    s_restarts = s_wakes = s_confirms = s_guard_starts = s_guard_stops = 0;
    s_guard_on = false;
    panel_nvs_byte_set("setuprvt", "pend", 1);
    panel_nvs_byte_set("setuprvt", "boots", 0);
    panel_nvs_text_set("setuprvt", "src", "page");
}

/* A reset: an image still on probation goes back to the probe, whose screen is black; else the panel boots and counts its trial. */
static bool panel_boots(confirm_boot_t *step)
{
    if (s_updated) {
        return false;
    }
    *step = screen_confirm_boot();
    return true;
}

static void four_taps(confirm_ask_t *ask)
{
    confirm_ask_begin(ask, CONFIRM_TOUCH, 0, "", 0);
    touch_shown(ask, 4);
}

/* The sequence that left the 86 box black: a bad clock stored, a page install, the corner taps, the Wi-Fi step, a restart. */
static void test_page_install_confirmed_is_final(void)
{
    printf("a page install on probation: corner taps, the Wi-Fi step, a restart\n");
    reset();
    panel_config_t slow = board("confirmed-board");
    slow.rgb.pclk_hz = 12000000;        /* the clock the box stopped at, stored on trial */
    panel_settings_propose(&slow, "display", false);
    page_install("page-board");         /* the page erases all of it */
    s_updated = true;                   /* the probe's handover: the panel is on probation */
    confirm_boot_t step;
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK, "the first boot asks");
    confirm_ask_t ask;
    four_taps(&ask);
    CHECK(ask.state == CONFIRM_KEPT, "four taps keep it");
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 1 && !s_updated, "the person's taps end the probation");
    CHECK(!pending() && s_have_current && !strcmp(s_current.id, "page-board"), "the configuration is final");
    CHECK(panel_boots(&step) && step == CONFIRM_BOOT_NOTHING, "the Wi-Fi step's restart boots the panel, not the probe, and asks nothing");
    CHECK(panel_boots(&step) && step == CONFIRM_BOOT_NOTHING && s_have_current && !strcmp(s_current.id, "page-board"),
          "and so does the next one, on the confirmed configuration");
    CHECK(s_restarts == 0, "nothing reverted or restarted");
}

/* A board without touch: the digits its glass shows, typed on the page. */
static void test_page_install_digits_is_final(void)
{
    printf("a page install on a board without touch: the number on the glass\n");
    reset();
    page_install("no-touch-board");
    s_updated = true;
    confirm_boot_t step;
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "42", 0);
    CHECK(!confirm_ask_digits(&ask, "41") && ask.state == CONFIRM_ASKING, "a wrong number keeps asking");
    CHECK(confirm_ask_digits(&ask, "42") && ask.state == CONFIRM_KEPT, "the number shown keeps it");
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 1 && !s_updated && !pending(), "the typed number ends the trial and the probation");
    CHECK(panel_boots(&step) && step == CONFIRM_BOOT_NOTHING && !strcmp(s_current.id, "no-touch-board"),
          "a restart boots the panel on it");
    CHECK(panel_nvs_byte_get("setuprvt", "boots", 0) == 0 && strstr(last_report(), "\"input\":\"digits\"") != NULL,
          "reported as digits");
}

/* Only a person's answer ends the probation. */
static void test_only_a_person_ends_probation(void)
{
    printf("what does not end the probation\n");
    confirm_ask_t ask;
    reset();
    page_install("p");
    s_updated = true;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 0 && s_updated, "a timeout leaves it on probation");

    page_install("p");
    s_updated = true;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_bench(&ask);
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 0 && s_updated, "a lab bench's keep leaves it on probation");

    page_install("p");
    s_updated = true;
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_DIGITS, 0, "", 0);
    confirm_ask_skip(&ask);
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 0 && s_updated, "a skipped check leaves it on probation");

    page_install("p");
    s_updated = true;
    screen_confirm_boot();
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && s_confirms == 0 && s_updated, "a restart mid-test leaves it too");

    reset();
    panel_config_t next = board("next-board");
    s_updated = true;
    panel_settings_propose(&next, "serial", false);
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_KEYS, 0, "", 0);
    confirm_ask_key(&ask);
    screen_confirm_verdict(&ask);
    CHECK(s_confirms == 1, "a key press on a keyed board does end it");
}

/* HW-196: the revert of a timing change is not left to the display it may have stopped. */
static void test_trial_guard(void)
{
    printf("a timing trial whose display start never returns\n");
    reset();
    panel_config_t slow = board("confirmed-board");
    slow.rgb.pclk_hz = 12000000;
    CHECK(panel_settings_propose(&slow, "display", false) == ESP_OK && !s_guard_on, "proposed: nothing armed yet");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && s_guard_on && s_guard_starts == 1,
          "the asking boot arms the guard before anything starts the display");
    /* panel_display_start() hangs here: no verdict, the guard's timer or the watchdog restarts the panel */
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && s_current.rgb.pclk_hz == 0 && s_restarts == 1,
          "the restart reverts it: the old clock is back");
    CHECK(!s_guard_on && s_guard_stops == 1, "and the guard is stopped");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_NOTHING && !s_guard_on, "a boot with nothing on trial arms nothing");

    reset();
    panel_settings_propose(&slow, "display", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    four_taps(&ask);
    screen_confirm_verdict(&ask);
    CHECK(!s_guard_on && s_guard_stops == 1, "a verdict kept stops it");
}

/* tools/setupline.py with nobody at the glass: the broker's side of the trial is the one fallback left. */
static void test_setupline_with_nobody(void)
{
    printf("a setup line over MQTT, nobody at the glass\n");
    reset();
    panel_config_t sent = board("confirmed-board");
    sent.swap_xy = true;
    CHECK(panel_settings_propose(&sent, "mqtt", false) == ESP_OK && pending(), "stored on trial");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && s_guard_on, "asked at the first boot");
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_REVERT && !s_current.swap_xy && s_restarts == 1,
          "no verdict by the second boot: the previous configuration comes back");
    CHECK(s_confirms == 0, "and no image was confirmed for it");
    char note[160] = "";
    panel_nvs_text_get("setuprvt", "why", note, sizeof(note));
    CHECK(s_mqtt_said >= 1 && strstr(note, "\"reverted\":true") != NULL && strstr(note, "back on confirmed-board") != NULL,
          "the reverted line waits for the broker");
    reset();
    panel_settings_propose(&sent, "mqtt", false);
    screen_confirm_boot();
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    confirm_ask_tick(&ask, CONFIRM_SECONDS * 1000);
    screen_confirm_verdict(&ask);
    CHECK(!s_current.swap_xy && s_restarts == 1 && s_confirms == 0, "30 s with nobody reverts it as well");
}

/* A panel no setup was ever confirmed on gives the person twice the time; afterwards a change has the usual one. */
static void test_first_start_window(void)
{
    printf("a panel's first start waits 60 s, a later change 30 s\n");
    reset();
    panel_nvs_erase("setuprvt", "kept");   /* nothing was ever confirmed here */
    panel_config_t first = board("first-board");
    panel_settings_propose(&first, "page", false);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && s_guard_seconds == 60, "the guard is armed for the 60 s window");
    confirm_ask_t ask;
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    CHECK(ask.seconds == 60 && confirm_seconds_left(&ask, 0) == 60, "the countdown starts at 60 s");
    confirm_ask_tick(&ask, 59999);
    CHECK(ask.state == CONFIRM_ASKING, "still asking a millisecond before 60 s");
    confirm_ask_tick(&ask, 60000);
    CHECK(ask.state == CONFIRM_REVERTED && ask.reason == CONFIRM_REASON_TIMEOUT, "at 60 s it is reverted");
    screen_confirm_verdict(&ask);
    panel_settings_propose(&first, "page", false);
    screen_confirm_boot();
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    CHECK(ask.seconds == 60, "nothing was confirmed by the revert: 60 s again");
    touch_shown(&ask, CONFIRM_CORNERS);
    screen_confirm_verdict(&ask);
    panel_config_t next = board("next-board");
    panel_settings_propose(&next, "mqtt", false);
    CHECK(screen_confirm_boot() == CONFIRM_BOOT_ASK && s_guard_seconds == 30, "after a confirmed setup the guard is armed for 30 s");
    confirm_ask_begin(&ask, CONFIRM_TOUCH, 0, "", 0);
    CHECK(ask.seconds == 30 && confirm_seconds_left(&ask, 0) == 30, "and the countdown starts at 30 s");
}

int main(void)
{
    test_boot_steps();
    test_kept();
    test_timeout();
    test_no_deadline();
    test_restart_mid_confirm();
    test_live();
    test_second_proposal();
    test_same_line_on_trial();
    test_no_previous();
    test_digits_and_keys();
    test_restore();
    test_free_fields();
    test_asking_fields();
    test_restore_across_fields();
    test_button_keeps_later();
    test_button_refused_first_setup();
    test_queue();
    test_opted_out_before();
    test_report_contents();
    test_geometry();
    test_wrong_mappings_fail();
    test_raw_points();
    test_panel_id();
    test_live_try();
    test_digits_fallback();
    test_bench();
    test_skipped();
    test_install();
    test_install_reverted();
    test_carry();
    test_update_keeps_kept();
    test_revert_keeps_board();
    test_grandfathered();
    test_fitted_by_the_test();
    test_fit_handed_on();
    test_unmap_wraps();
    test_touch_derivation();
    test_derived_trial();
    test_derived_try();
    test_derivation_refused();
    test_recorded_tab5();
    test_page_install_confirmed_is_final();
    test_page_install_digits_is_final();
    test_only_a_person_ends_probation();
    test_trial_guard();
    test_setupline_with_nobody();
    test_first_start_window();
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
