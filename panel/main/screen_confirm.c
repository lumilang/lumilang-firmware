/* @req HW-73 @req HW-72 @req HW-75
 * Propose, ask, keep or revert, and the report each verdict leaves. NVS "setuprvt" holds the trial (pend, boots,
 * src, in, why), the digests of the configurations last kept and last refused (kept, refused; ksrc grandfathered
 * when an update kept it) and the probe's install marker (fresh), "screenq" the
 * reports (r0..r2, next, dropped), "prefs" share and the panel's random id (pid). */
#include "screen_confirm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "xpt2046_fit.h"

#define TRIAL "setuprvt"
#define QUEUE "screenq"
#define PREFERENCES "prefs"

/* panel_confirm.c on a board, the test's fakes on a host. */
const char *panel_confirm_firmware(void);
void panel_confirm_random(uint8_t *out, size_t size);

static const char *const CORNER_NAMES[CONFIRM_CORNERS] = {"top-left", "top-right", "bottom-right", "bottom-left"};

const char *confirm_corner_name(confirm_corner_t corner)
{
    return corner < CONFIRM_CORNERS ? CORNER_NAMES[corner] : "none";
}

const char *confirm_input_name(confirm_input_t input)
{
    return input == CONFIRM_TOUCH ? "touch" : input == CONFIRM_KEYS ? "keys" : input == CONFIRM_DIGITS ? "digits"
         : input == CONFIRM_BENCH ? "bench" : "none";
}

const char *confirm_reason_name(confirm_reason_t reason)
{
    return reason == CONFIRM_REASON_TIMEOUT ? "timeout" : reason == CONFIRM_REASON_RESTARTED ? "restarted"
         : reason == CONFIRM_REASON_DIGITS ? "digits" : reason == CONFIRM_REASON_MISSES ? "misses"
         : reason == CONFIRM_REASON_USER ? "user" : reason == CONFIRM_REASON_CALIBRATION ? "calibration" : "";
}

/* ---- the trial ------------------------------------------------------------------------------------------------ */

confirm_boot_t confirm_boot_step(bool pending, int boots)
{
    if (!pending) {
        return CONFIRM_BOOT_NOTHING;
    }
    return boots <= 1 ? CONFIRM_BOOT_ASK : CONFIRM_BOOT_REVERT;
}

static bool trial_pending(void)
{
    return panel_nvs_byte_get(TRIAL, "pend", 0) != 0;
}

static void trial_start(const char *source, bool live)
{
    panel_nvs_byte_set(TRIAL, "pend", 1);
    panel_nvs_byte_set(TRIAL, "boots", live ? 1 : 0);
    panel_nvs_text_set(TRIAL, "src", source);
    panel_nvs_erase(TRIAL, "in");
}

static void trial_end(void)
{
    panel_nvs_erase(TRIAL, "pend");
    panel_nvs_erase(TRIAL, "boots");
    panel_nvs_erase(TRIAL, "src");
    panel_nvs_erase(TRIAL, "in");
}

/* FNV-1a over the configuration's setup line, eight hex digits; false when it has none. A change to what
 * panel_setup_line() writes for a stored configuration changes its digest, and the panel asks once more. */
static bool config_digest(const panel_config_t *config, char digest[9])
{
    char *line = malloc(512);
    bool made = line && panel_setup_line(config, line, 512) > 0;
    uint32_t hash = 2166136261u;
    for (const char *at = line; made && *at; at++) {
        hash = (hash ^ (uint8_t) *at) * 16777619u;
    }
    snprintf(digest, 9, "%08lx", (unsigned long) hash);
    free(line);
    return made;
}

static bool digest_is(const char *key, const panel_config_t *config)
{
    char digest[9], stored[9];
    return config_digest(config, digest) && panel_nvs_text_get(TRIAL, key, stored, sizeof(stored)) && !strcmp(digest, stored);
}

static void digest_note(const char *key, const panel_config_t *config)
{
    char digest[9];
    if (config_digest(config, digest)) {
        panel_nvs_text_set(TRIAL, key, digest);
    }
}

void screen_confirm_carry(const panel_config_t *before)
{
    panel_config_t after;
    if (digest_is("kept", before) && panel_config_load(&after) == ESP_OK) {
        digest_note("kept", &after);
    }
}

void screen_confirm_bench_kept(void)
{
    panel_config_t config;
    if (panel_config_load(&config) == ESP_OK) {
        digest_note("kept", &config);
    }
}

/* @req HW-40. A kept fit goes into the configuration as its tcal and is stored; on a failed store, as stored: unfitted. */
static void store_fit(panel_config_t *config, const confirm_ask_t *ask)
{
    if (ask->state != CONFIRM_KEPT || !ask->fitting || ask->input != CONFIRM_TOUCH) {
        return;
    }
    memcpy(config->touch_calibration, ask->fit, sizeof(config->touch_calibration));
    if (panel_config_store(config) != ESP_OK) {
        memset(config->touch_calibration, -1, sizeof(config->touch_calibration));
    }
}

static void plain_text(char *out, size_t size, const char *text);

/* An update over the air from an image that kept no digest: the configuration it ran is kept, never tested unattended. */
static void grandfather(const panel_config_t *config)
{
    char id[32];
    digest_note("kept", config);
    panel_nvs_text_set(TRIAL, "ksrc", "grandfathered");
    plain_text(id, sizeof(id), config->id);
    printf("{\"t\":\"confirm\",\"state\":\"grandfathered\",\"id\":\"%s\"}\n", id);
    fflush(stdout);
}

/* The first boot after an install: a configuration that describes a panel and that no verdict kept or refused goes on
 * trial, unless an update over the air brought it from an older image; panelprev stays the one to go back to only if a
 * verdict kept it. */
static void install_trial(bool fresh)
{
    panel_config_t config;   /* one at a time: app_main's stack holds another */
    char kept[9];
    panel_config_load(&config);   /* none stored: the image's built-in one, or no id */
    if (!config.id[0] || digest_is("kept", &config) || digest_is("refused", &config)) {
        return;
    }
    if (!fresh && !panel_nvs_text_get(TRIAL, "kept", kept, sizeof(kept)) && panel_ota_unconfirmed()) {
        grandfather(&config);
        return;
    }
    if (panel_config_previous(&config) != ESP_OK || !digest_is("kept", &config)) {
        panel_config_forget_previous();
    }
    trial_start("install", false);
}

esp_err_t panel_settings_propose(const panel_config_t *config, const char *source, bool live)
{
    bool pending = trial_pending();
    /* On trial, panelprev already holds the last confirmed one: keeping the proposal there would lose it. */
    esp_err_t outcome = pending ? ESP_OK : panel_config_keep_previous();
    if (outcome != ESP_OK) {
        return outcome;
    }
    trial_start(source, live);   /* before the store: a reset between the two must not leave it unconfirmed */
    outcome = panel_config_store(config);
    if (outcome != ESP_OK) {
        if (!pending) {
            trial_end();
        }
        return outcome;
    }
    if (live) {
        panel_confirm_wake();
    }
    return ESP_OK;
}

static void report_verdict(const panel_config_t *config, const confirm_ask_t *ask);
static void say_verdict(const confirm_ask_t *ask, const char *back_on);
static void try_interrupted(void);

esp_err_t screen_confirm_restore(char *id, size_t size)
{
    bool pending = trial_pending();
    panel_config_t config;
    if (pending && screen_confirm_sharing() && panel_config_load(&config) == ESP_OK) {
        confirm_ask_t ask = {.input = (confirm_input_t) panel_nvs_byte_get(TRIAL, "in", CONFIRM_NONE),
                             .state = CONFIRM_REVERTED, .reason = CONFIRM_REASON_USER};
        report_verdict(&config, &ask);   /* "nothing usable on screen": reverted at once, reported once */
    }
    if (!pending) {
        trial_start("restore", false);
    }
    esp_err_t outcome = panel_config_restore(id, size);
    if (pending ? outcome == ESP_OK : outcome != ESP_OK) {
        trial_end();
    }
    return outcome;
}

void screen_confirm_asking(confirm_input_t input)
{
    panel_nvs_byte_set(TRIAL, "in", (int) input);
}

confirm_boot_t screen_confirm_boot(void)
{
    try_interrupted();
    bool fresh = panel_nvs_byte_get(TRIAL, "fresh", 0) != 0;   /* the probe booted this image: an install */
    panel_nvs_erase(TRIAL, "fresh");
    if (!trial_pending()) {
        install_trial(fresh);
    }
    if (!trial_pending()) {
        return CONFIRM_BOOT_NOTHING;
    }
    int boots = panel_nvs_byte_get(TRIAL, "boots", 0) + 1;
    panel_nvs_byte_set(TRIAL, "boots", boots > 255 ? 255 : boots);
    confirm_boot_t step = confirm_boot_step(true, boots);
    if (step == CONFIRM_BOOT_ASK) {
        panel_confirm_wake();
    } else {
        confirm_ask_t ask = {.input = (confirm_input_t) panel_nvs_byte_get(TRIAL, "in", CONFIRM_NONE),
                             .state = CONFIRM_REVERTED, .reason = CONFIRM_REASON_RESTARTED};
        if (ask.input > CONFIRM_NONE) {
            ask.input = CONFIRM_NONE;
        }
        screen_confirm_verdict(&ask);
    }
    return step;
}

/* ---- asking --------------------------------------------------------------------------------------------------- */

void confirm_ask_begin(confirm_ask_t *ask, confirm_input_t input, int64_t now_ms, const char *digits, uint32_t shuffle)
{
    memset(ask, 0, sizeof(*ask));
    ask->input = input;
    ask->state = CONFIRM_ASKING;
    ask->deadline_ms = now_ms + CONFIRM_SECONDS * 1000;
    ask->started_ms = now_ms;
    snprintf(ask->digits, sizeof(ask->digits), "%s", digits ? digits : "");
    for (int corner = 0; corner < CONFIRM_CORNERS; corner++) {
        ask->order[corner] = (uint8_t) corner;
    }
    for (int last = CONFIRM_CORNERS - 1; last > 0; last--) {   /* Fisher-Yates */
        int pick = (int) (shuffle % (uint32_t) (last + 1));
        shuffle /= (uint32_t) (last + 1);
        uint8_t kept = ask->order[last];
        ask->order[last] = ask->order[pick];
        ask->order[pick] = kept;
    }
}

confirm_corner_t confirm_ask_target(const confirm_ask_t *ask)
{
    return ask->input == CONFIRM_TOUCH && ask->state == CONFIRM_ASKING && ask->step < CONFIRM_CORNERS
         ? (confirm_corner_t) ask->order[ask->step] : CONFIRM_CORNERS;
}

int confirm_target_pixels(double dpi, int width, int height)
{
    long hundredths = (long) (dpi * 100 + 0.5);
    int pixels = (int) ((CONFIRM_TARGET_MILLIMETRES * hundredths + 2539) / 2540);   /* rounded up: a minimum, as TOUCH.md says */
    int most = (width < height ? width : height) / 4;
    return pixels < most ? pixels : most;
}

void confirm_corner_box(const confirm_geometry_t *geometry, confirm_corner_t corner, int *x, int *y)
{
    int target = geometry->target, target_x = geometry->target_x;
    int left = 0, top = 0, right = geometry->width - target_x, bottom = geometry->height - target;
    if (geometry->round) {
        int radius = (geometry->width < geometry->height ? geometry->width : geometry->height) / 2;
        int along = radius * 72 / 100 * 7071 / 10000;   /* 72 % of the radius, on the 45 degree diagonal */
        left = geometry->width / 2 - along - target_x / 2;
        top = geometry->height / 2 - along - target / 2;
        right = geometry->width / 2 + along - target_x / 2;
        bottom = geometry->height / 2 + along - target / 2;
    }
    *x = corner == CONFIRM_TOP_LEFT || corner == CONFIRM_BOTTOM_LEFT ? left : right;
    *y = corner == CONFIRM_TOP_LEFT || corner == CONFIRM_TOP_RIGHT ? top : bottom;
}

static uint16_t since(const confirm_ask_t *ask, int64_t now_ms)
{
    int64_t at = now_ms - ask->started_ms;
    return (uint16_t) (at < 0 ? 0 : at > 65535 ? 65535 : at);
}

static void keep_touch(confirm_ask_t *ask, int x, int y, confirm_corner_t shown, bool hit, int64_t now_ms)
{
    if (ask->touch_count == CONFIRM_TOUCHES_MAX) {
        ask->touches_dropped++;
        return;
    }
    ask->touches[ask->touch_count++] = (confirm_touch_t) {.shown_ms = ask->shown_ms, .down_ms = since(ask, now_ms),
        .raw_x = -1, .raw_y = -1, .x = (int16_t) x, .y = (int16_t) y, .strength = -1, .shown = (uint8_t) shown, .hit = hit};
}

void confirm_ask_raw(confirm_ask_t *ask, int raw_x, int raw_y, int strength)
{
    if (ask->touch_count > 0) {
        confirm_touch_t *last = &ask->touches[ask->touch_count - 1];
        last->raw_x = (int16_t) raw_x;
        last->raw_y = (int16_t) raw_y;
        last->strength = (int16_t) strength;
    }
}

void confirm_ask_release(confirm_ask_t *ask, int64_t now_ms)
{
    if (ask->touch_count > 0 && ask->touches[ask->touch_count - 1].up_ms == 0) {
        ask->touches[ask->touch_count - 1].up_ms = since(ask, now_ms);
    }
}

void confirm_touch_unmap(bool swap_xy, bool mirror_x, bool mirror_y, int x_max, int y_max, int *x, int *y)
{
    if (swap_xy) {
        int kept = *x;
        *x = *y;
        *y = kept;
    }
    *x = mirror_x ? x_max - *x : *x;
    *y = mirror_y ? y_max - *y : *y;
}

int confirm_ask_touch(confirm_ask_t *ask, int x, int y, const confirm_geometry_t *geometry, int64_t now_ms)
{
    confirm_corner_t shown = confirm_ask_target(ask);
    if (shown == CONFIRM_CORNERS) {
        return -1;
    }
    ask->geometry = *geometry;
    int left, top;
    confirm_corner_box(geometry, shown, &left, &top);
    /* Unfitted, the mapped point means nothing: the press is the tap, and the fit judges the four. */
    bool hit = ask->fitting || (x >= left && x < left + geometry->target_x && y >= top && y < top + geometry->target);
    keep_touch(ask, x, y, shown, hit, now_ms);
    if (hit) {
        ask->reached |= (uint8_t) (1u << shown);
        ask->shown_ms = since(ask, now_ms);   /* the next target appears now */
        if (++ask->step == CONFIRM_CORNERS && !ask->fitting) {
            ask->state = CONFIRM_KEPT;
        }
        return (int) shown;
    }
    if (++ask->misses >= CONFIRM_MISSES) {
        ask->state = CONFIRM_REVERTED;
        ask->reason = CONFIRM_REASON_MISSES;
    }
    return -1;
}

bool confirm_needs_fit(const panel_config_t *config)
{
    const int *numbers = config->touch_calibration;
    xpt_cal_t fit = {numbers[0], numbers[1], numbers[2], numbers[3], numbers[4]};
    return !strncasecmp(config->touch_controller, "XPT2046", 7) && !xpt_cal_ok(&fit);
}

void confirm_ask_fitting(confirm_ask_t *ask)
{
    ask->fitting = ask->input == CONFIRM_TOUCH;
}

bool confirm_ask_taps(const confirm_ask_t *ask, int x[CONFIRM_CORNERS], int y[CONFIRM_CORNERS],
                      int raw_x[CONFIRM_CORNERS], int raw_y[CONFIRM_CORNERS])
{
    if (!ask->fitting || ask->state != CONFIRM_ASKING || ask->step != CONFIRM_CORNERS || ask->touch_count != CONFIRM_CORNERS) {
        return false;
    }
    for (int tap = 0; tap < CONFIRM_CORNERS; tap++) {
        const confirm_touch_t *touch = &ask->touches[tap];
        if (touch->raw_x < 0 || touch->raw_y < 0) {
            return false;
        }
        confirm_corner_box(&ask->geometry, (confirm_corner_t) touch->shown, &x[tap], &y[tap]);
        x[tap] += ask->geometry.target_x / 2;
        y[tap] += ask->geometry.target / 2;
        raw_x[tap] = touch->raw_x;
        raw_y[tap] = touch->raw_y;
    }
    return true;
}

void confirm_ask_fitted(confirm_ask_t *ask, const int *fit)
{
    if (!ask->fitting || ask->state != CONFIRM_ASKING) {
        return;
    }
    if (fit) {
        memcpy(ask->fit, fit, sizeof(ask->fit));
    }
    ask->state = fit ? CONFIRM_KEPT : CONFIRM_REVERTED;
    ask->reason = fit ? CONFIRM_REASON_NONE : CONFIRM_REASON_CALIBRATION;
}

void confirm_ask_switch_digits(confirm_ask_t *ask)
{
    if (ask->state == CONFIRM_ASKING && ask->input == CONFIRM_TOUCH) {
        ask->input = CONFIRM_DIGITS;
        ask->fitting = false;   /* no taps to fit: touch runs on what it had */
    }
}

void confirm_ask_bench(confirm_ask_t *ask)
{
    if (ask->state == CONFIRM_ASKING) {
        ask->input = CONFIRM_BENCH;
        ask->state = CONFIRM_KEPT;
    }
}

void confirm_ask_key(confirm_ask_t *ask)
{
    if (ask->state == CONFIRM_ASKING && ask->input == CONFIRM_KEYS) {
        ask->state = CONFIRM_KEPT;
    }
}

bool confirm_ask_digits(confirm_ask_t *ask, const char *typed)
{
    if (ask->state != CONFIRM_ASKING || ask->input != CONFIRM_DIGITS) {
        return false;
    }
    if (!strcmp(typed, ask->digits)) {
        ask->state = CONFIRM_KEPT;
        return true;
    }
    if (++ask->wrong_digits >= CONFIRM_DIGIT_TRIES) {
        ask->state = CONFIRM_REVERTED;
        ask->reason = CONFIRM_REASON_DIGITS;
    }
    return false;
}

void confirm_ask_tick(confirm_ask_t *ask, int64_t now_ms)
{
    if (ask->state == CONFIRM_ASKING && now_ms >= ask->deadline_ms) {
        ask->state = CONFIRM_REVERTED;
        ask->reason = CONFIRM_REASON_TIMEOUT;
    }
}

int confirm_seconds_left(const confirm_ask_t *ask, int64_t now_ms)
{
    int64_t left = ask->deadline_ms - now_ms;
    return left <= 0 ? 0 : (int) ((left + 999) / 1000);
}

/* ---- the report ----------------------------------------------------------------------------------------------- */

/* `text` as a JSON string's bytes; a quote, backslash or control byte (none in a valid line) becomes '?'. */
static void plain_text(char *out, size_t size, const char *text)
{
    size_t at = 0;
    for (; text && *text && at + 1 < size; text++) {
        unsigned char byte = (unsigned char) *text;
        out[at++] = byte < 0x20 || byte == '"' || byte == '\\' || byte > 0x7e ? '?' : (char) byte;
    }
    out[at] = '\0';
}

/* `,"key":[corner names]` for the corners whose bit in `mask` is set. */
static void corner_list(char *out, size_t size, const char *key, unsigned mask)
{
    size_t at = (size_t) snprintf(out, size, ",\"%s\":[", key);
    for (int corner = 0; corner < CONFIRM_CORNERS && at < size; corner++) {
        if (mask & (1u << corner)) {
            at += (size_t) snprintf(out + at, size - at, "%s\"%s\"", out[at - 1] == '[' ? "" : ",", CORNER_NAMES[corner]);
        }
    }
    snprintf(out + at, at < size ? size - at : 0, "]");
}

/* `,"evidence":{...}` for a touch test: the screen (both densities where pixels are not square), the order shown, the
 * panel's counts and every press as [shown, down, up, raw x, raw y, x, y, strength, corner shown, hit]. @req HW-95 */
static void touch_evidence(char *out, size_t size, const confirm_ask_t *ask)
{
    out[0] = '\0';
    if (ask->touch_count == 0) {
        return;
    }
    const confirm_geometry_t *geometry = &ask->geometry;
    long across = (long) (geometry->dpi_x * 100 + 0.5), down = (long) (geometry->dpi_y * 100 + 0.5);
    char densities[64] = "";   /* -Wformat-truncation sizes two longs, not dpi <= 2000 */
    if (across != down) {
        snprintf(densities, sizeof(densities), ",\"dpi_x\":%ld.%02ld,\"dpi_y\":%ld.%02ld", across / 100, across % 100,
                 down / 100, down % 100);
    }
    /* setup.js's checkEvidence() refuses a key it does not list: a new one waits for it there. */
    int at = snprintf(out, size, ",\"evidence\":{\"w\":%d,\"h\":%d,\"dpi\":%d%s,\"target\":%d,\"round\":%s,\"rotation\":%d,"
                      "\"order\":[%d,%d,%d,%d],\"counters\":{\"frames\":%lu,\"touch_samples\":%lu,\"touch_errors\":%lu},\"events\":[",
                      geometry->width, geometry->height, (int) (geometry->dpi_y + 0.5), densities, geometry->target, geometry->round ? "true" : "false",
                      geometry->rotation, ask->order[0], ask->order[1], ask->order[2], ask->order[3],
                      (unsigned long) ask->counters.frames, (unsigned long) ask->counters.touch_samples,
                      (unsigned long) ask->counters.touch_errors);
    for (int index = 0; index < ask->touch_count && at > 0 && (size_t) at < size; index++) {
        const confirm_touch_t *touch = &ask->touches[index];
        at += snprintf(out + at, size - (size_t) at, "%s[%u,%u,%u,%d,%d,%d,%d,%d,%u,%u]", index ? "," : "", touch->shown_ms,
                       touch->down_ms, touch->up_ms, touch->raw_x, touch->raw_y, touch->x, touch->y, touch->strength,
                       touch->shown, touch->hit);
    }
    if (at > 0 && (size_t) at < size) {
        snprintf(out + at, size - (size_t) at, "],\"dropped\":%d}", ask->touches_dropped);
    }
}

int confirm_report_json(char *out, size_t size, const confirm_report_t *report, const confirm_ask_t *ask)
{
    char config[512], source[16], firmware[64], corners[160] = "", reason[32] = "", seconds[48] = "";
    plain_text(config, sizeof(config), report->config);
    plain_text(source, sizeof(source), report->source);
    plain_text(firmware, sizeof(firmware), report->firmware);
    bool kept = ask->state == CONFIRM_KEPT;
    if (!kept && ask->input == CONFIRM_TOUCH && ask->reason != CONFIRM_REASON_RESTARTED) {
        corner_list(corners, sizeof(corners) / 2, "reached", ask->reached);
        corner_list(corners + strlen(corners), sizeof(corners) - strlen(corners), "unreached",
                    ~ask->reached & CONFIRM_ALL_CORNERS);
    }
    if (!kept) {
        snprintf(reason, sizeof(reason), ",\"reason\":\"%s\"", confirm_reason_name(ask->reason));
    }
    if (ask->elapsed_ms > 0) {
        snprintf(seconds, sizeof(seconds), ",\"seconds\":%d", (ask->elapsed_ms + 500) / 1000);
    }
    if (ask->misses > 0) {
        size_t at = strlen(seconds);
        snprintf(seconds + at, sizeof(seconds) - at, ",\"misses\":%d", ask->misses);
    }
    char *evidence = malloc(CONFIRM_REPORT_MAX);   /* off the stack: the verdict may run on the console's task */
    if (!evidence) {
        return -1;
    }
    touch_evidence(evidence, CONFIRM_REPORT_MAX, ask);
    int length = snprintf(out, size, "{\"schema\":\"screen/1\",\"id\":\"%s\",\"config\":\"%s\",\"result\":{\"ok\":%s,"
                          "\"input\":\"%s\"%s%s%s%s},\"source\":\"%s\",\"firmware\":\"%s\",\"panel\":\"%s\",\"dropped\":%lu}",
                          report->id, config, kept ? "true" : "false", confirm_input_name(ask->input), reason, corners,
                          seconds, evidence, source, firmware, report->panel ? report->panel : "", (unsigned long) report->dropped);
    free(evidence);
    return length > 0 && (size_t) length < size ? length : -1;
}

int confirm_report_body(char *out, size_t size, const char *queued, const char *record, const char *client_kind)
{
    size_t length = strlen(queued);
    if (length < 2 || queued[length - 1] != '}') {
        return -1;
    }
    int written = snprintf(out, size, "%.*s,\"record\":%s,\"client\":{\"kind\":\"%s\"}}", (int) (length - 1), queued,
                           record && record[0] == '{' ? record : "null", client_kind);
    return written > 0 && (size_t) written < size ? written : -1;
}

/* ---- sharing and the queue ------------------------------------------------------------------------------------ */

bool screen_confirm_sharing(void)
{
    return panel_nvs_byte_get(PREFERENCES, "share", 1) != 0;
}

static void slot_key(char *key, size_t size, int slot)
{
    snprintf(key, size, "r%d", slot);
}

void screen_confirm_share(bool on)
{
    panel_nvs_byte_set(PREFERENCES, "share", on ? 1 : 0);
    if (on) {
        return;
    }
    for (int slot = 0; slot < CONFIRM_QUEUE_MAX; slot++) {
        char key[4];
        slot_key(key, sizeof(key), slot);
        panel_nvs_erase(QUEUE, key);
    }
    panel_nvs_erase(QUEUE, "dropped");
    panel_nvs_erase(PREFERENCES, "pid");
}

/* The drop count a queued body carries. */
static uint32_t carried(const char *body)
{
    const char *at = strstr(body, "\"dropped\":");
    return at ? (uint32_t) strtoul(at + 10, NULL, 10) : 0;
}

/* Into the next slot, the oldest dropped and counted when the queue is full; the count rides on this report. */
static void queue_report(confirm_report_t *report, const confirm_ask_t *ask)
{
    int next = panel_nvs_byte_get(QUEUE, "next", 0) % CONFIRM_QUEUE_MAX;
    char key[4], *body = malloc(CONFIRM_REPORT_MAX);
    if (!body) {
        panel_nvs_count_set(QUEUE, "dropped", panel_nvs_count_get(QUEUE, "dropped") + 1);
        return;
    }
    slot_key(key, sizeof(key), next);
    report->dropped = panel_nvs_count_get(QUEUE, "dropped");
    if (panel_nvs_text_get(QUEUE, key, body, CONFIRM_REPORT_MAX)) {
        report->dropped += 1 + carried(body);
    }
    if (confirm_report_json(body, CONFIRM_REPORT_MAX, report, ask) < 0) {
        panel_nvs_count_set(QUEUE, "dropped", report->dropped + 1);
    } else {
        panel_nvs_text_set(QUEUE, key, body);
        panel_nvs_byte_set(QUEUE, "next", (next + 1) % CONFIRM_QUEUE_MAX);
        panel_nvs_count_set(QUEUE, "dropped", 0);
    }
    free(body);
}

int screen_confirm_queued(bool (*visit)(const char *body, void *context), void *context)
{
    int next = panel_nvs_byte_get(QUEUE, "next", 0) % CONFIRM_QUEUE_MAX, visited = 0;
    char *body = malloc(CONFIRM_REPORT_MAX);
    for (int step = 0; body && step < CONFIRM_QUEUE_MAX; step++) {
        char key[4];
        slot_key(key, sizeof(key), (next + step) % CONFIRM_QUEUE_MAX);
        if (panel_nvs_text_get(QUEUE, key, body, CONFIRM_REPORT_MAX)) {
            visited++;
            if (visit && !visit(body, context)) {
                break;
            }
        }
    }
    free(body);
    return visited;
}

bool screen_confirm_acknowledge(const char *id)
{
    char needle[48], *body = malloc(CONFIRM_REPORT_MAX);
    bool found = false;
    snprintf(needle, sizeof(needle), "\"id\":\"%.32s\"", id);
    for (int slot = 0; body && !found && slot < CONFIRM_QUEUE_MAX; slot++) {
        char key[4];
        slot_key(key, sizeof(key), slot);
        if (panel_nvs_text_get(QUEUE, key, body, CONFIRM_REPORT_MAX) && strstr(body, needle)) {
            panel_nvs_erase(QUEUE, key);
            found = true;
        }
    }
    free(body);
    return found;
}

void screen_confirm_refused(const char *id)
{
    if (screen_confirm_acknowledge(id)) {
        panel_nvs_count_set(QUEUE, "dropped", panel_nvs_count_get(QUEUE, "dropped") + 1);
    }
}

/* ---- the verdict ---------------------------------------------------------------------------------------------- */

static void say_verdict(const confirm_ask_t *ask, const char *back_on)
{
    bool kept = ask->state == CONFIRM_KEPT;
    char unreached[96] = "", note[160];
    if (!kept && ask->input == CONFIRM_TOUCH && ask->reason != CONFIRM_REASON_RESTARTED) {
        corner_list(unreached, sizeof(unreached), "unreached", ~ask->reached & CONFIRM_ALL_CORNERS);
    }
    if (kept) {
        printf("{\"t\":\"confirm\",\"state\":\"kept\",\"input\":\"%s\"}\n", confirm_input_name(ask->input));
        snprintf(note, sizeof(note), "{\"t\":\"setup\",\"confirmed\":true,\"id\":\"%s\"}", back_on);
    } else {
        printf("{\"t\":\"confirm\",\"state\":\"reverted\",\"input\":\"%s\",\"reason\":\"%s\"%s,"
               "\"back_on\":\"%s\"}\n", confirm_input_name(ask->input), confirm_reason_name(ask->reason), unreached, back_on);
        snprintf(note, sizeof(note), "{\"t\":\"setup\",\"reverted\":true,\"note\":\"not confirmed on the glass (%s); "
                 "back on %s\"}", confirm_reason_name(ask->reason), back_on[0] ? back_on : "no configuration");
    }
    fflush(stdout);
    panel_nvs_text_set(TRIAL, "why", note);
    panel_setup_mqtt_connected();
}

static void report_line(const char *line, const confirm_ask_t *ask)
{
    char id[33], source[16] = "serial";
    uint8_t random[16];
    panel_confirm_random(random, sizeof(random));
    for (size_t at = 0; at < sizeof(random); at++) {
        snprintf(id + 2 * at, 3, "%02x", random[at]);
    }
    panel_nvs_text_get(TRIAL, "src", source, sizeof(source));
    char panel[33] = "";   /* drawn at the first kept configuration, never from a MAC (HW-75) */
    if (!panel_nvs_text_get(PREFERENCES, "pid", panel, sizeof(panel)) && ask->state == CONFIRM_KEPT) {
        panel_confirm_random(random, sizeof(random));
        for (size_t at = 0; at < sizeof(random); at++) {
            snprintf(panel + 2 * at, 3, "%02x", random[at]);
        }
        panel_nvs_text_set(PREFERENCES, "pid", panel);
    }
    confirm_report_t report = {.id = id, .config = line, .source = source, .firmware = panel_confirm_firmware(), .panel = panel};
    queue_report(&report, ask);
}

static void report_verdict(const panel_config_t *config, const confirm_ask_t *ask)
{
    char *line = malloc(512);
    if (!line || panel_setup_line(config, line, 512) < 0) {
        panel_nvs_count_set(QUEUE, "dropped", panel_nvs_count_get(QUEUE, "dropped") + 1);
    } else {
        report_line(line, ask);
    }
    free(line);
}

/* A live change being tried (panel_settings_try()): what keeps it and what undoes it. */
static void (*s_keep)(void), (*s_undo)(void);

esp_err_t panel_settings_try(const panel_config_t *tried, const char *source, void (*keep)(void), void (*undo)(void))
{
    char *line = malloc(512);
    if (!line || panel_setup_line(tried, line, 512) < 0) {
        free(line);
        return ESP_ERR_NO_MEM;
    }
    panel_nvs_text_set(TRIAL, "try", line);   /* nothing else is stored: a restart is the revert, reported once */
    panel_nvs_text_set(TRIAL, "src", source);
    panel_nvs_erase(TRIAL, "in");
    free(line);
    s_keep = keep;
    s_undo = undo;
    panel_confirm_wake();
    return ESP_OK;
}

/* The verdict on a live try: kept or undone, reported from the tried line; no restore, no restart. */
static void try_verdict(const confirm_ask_t *ask)
{
    char *line = malloc(512);
    if (line && panel_nvs_text_get(TRIAL, "try", line, 512) && screen_confirm_sharing() && ask->input != CONFIRM_BENCH) {
        report_line(line, ask);
    }
    free(line);
    panel_nvs_erase(TRIAL, "try");
    panel_nvs_erase(TRIAL, "src");
    void (*then)(void) = ask->state == CONFIRM_KEPT ? s_keep : s_undo;
    s_keep = s_undo = NULL;
    say_verdict(ask, "");
    if (then) {
        then();
    }
    panel_config_t config;
    if (ask->state == CONFIRM_KEPT && panel_config_load(&config) == ESP_OK) {
        store_fit(&config, ask);   /* after keep(), which stores the turn */
        digest_note("kept", &config);
    }
}

/* A live try a restart cut short: reverted by the restart itself, said once. */
static void try_interrupted(void)
{
    char *line = malloc(512);
    if (line && panel_nvs_text_get(TRIAL, "try", line, 512)) {
        confirm_ask_t ask = {.input = CONFIRM_NONE, .state = CONFIRM_REVERTED, .reason = CONFIRM_REASON_RESTARTED};
        if (screen_confirm_sharing()) {
            report_line(line, &ask);
        }
        panel_nvs_erase(TRIAL, "try");
        panel_nvs_erase(TRIAL, "src");
    }
    free(line);
}

void screen_confirm_verdict(const confirm_ask_t *ask)
{
    if (s_keep || s_undo) {
        try_verdict(ask);
        return;
    }
    panel_config_t config;
    char back_on[32] = "", source[16] = "";
    bool stored = panel_config_load(&config) == ESP_OK;
    if (stored) {
        store_fit(&config, ask);
    }
    if (stored && screen_confirm_sharing() && ask->input != CONFIRM_BENCH) {   /* a bench is no evidence */
        report_verdict(&config, ask);
    }
    if (ask->state == CONFIRM_KEPT) {
        trial_end();
        if (config.id[0]) {
            digest_note("kept", &config);
        }
        plain_text(back_on, sizeof(back_on), stored ? config.id : "");
        say_verdict(ask, back_on);
        return;
    }
    panel_nvs_text_get(TRIAL, "src", source, sizeof(source));
    if (!strcmp(source, "install") && config.id[0]) {
        digest_note("refused", &config);   /* a built-in one comes back after the revert: not asked at every boot */
    }
    esp_err_t restored = panel_config_restore(back_on, sizeof(back_on));
    if (restored == ESP_ERR_NOT_FOUND) {
        panel_config_forget();   /* nothing confirmed to go back to: not set up drives no pin */
        back_on[0] = '\0';
    }
    trial_end();
    plain_text(back_on, sizeof(back_on), back_on);
    say_verdict(ask, back_on);
    panel_confirm_restart();
}
