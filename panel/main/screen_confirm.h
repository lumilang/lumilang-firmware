#pragma once
/* @req HW-73 @req HW-72 @req HW-75
 * A board-settings change kept only once the glass confirms it, and the report it leaves. No IDF and no LVGL: the
 * NVS calls below are panel_config.c's on a board and panel/test/test_screen_confirm.c's fakes on a host. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panel.h"

#define CONFIRM_SECONDS 30
#define CONFIRM_FIRST_SECONDS 60   /* while no setup was ever confirmed on this panel: its owner meets the test for the first time */
#define CONFIRM_NO_DEADLINE INT64_MAX   /* @req HW-134 an e-paper trial waits for the answer, its refresh is slow and the cable may be loose */
#define CONFIRM_DIGIT_TRIES 3
#define CONFIRM_MISSES 3         /* touches outside the target shown before a test fails */
#define CONFIRM_QUEUE_MAX 3        /* three of CONFIRM_REPORT_MAX fit beside the configuration in a 24 KB NVS */
#define CONFIRM_REPORT_MAX 2048    /* one queued report: a setup line of at most 511, the outcome and its events */
#define CONFIRM_TOUCHES_MAX 24     /* presses kept as evidence; more are counted */
#define CONFIRM_TARGET_MILLIMETRES 10     /* lumilang/TOUCH.md's primary target */

/* CONFIRM_BENCH: answered by a lab image's `screen keep`; CONFIRM_SKIPPED: the person kept it unverified (`screen skip`).
 * Neither is evidence about the glass, so neither verdict is reported. CONFIRM_BUTTON (HW-144): a key pressed to keep a
 * later change; it says a person was there, not that the screen works, and is reported as its own input. */
typedef enum { CONFIRM_TOUCH, CONFIRM_KEYS, CONFIRM_DIGITS, CONFIRM_NONE, CONFIRM_BENCH, CONFIRM_SKIPPED, CONFIRM_BUTTON } confirm_input_t;
typedef enum { CONFIRM_TOP_LEFT, CONFIRM_TOP_RIGHT, CONFIRM_BOTTOM_RIGHT, CONFIRM_BOTTOM_LEFT, CONFIRM_CORNERS } confirm_corner_t;
typedef enum { CONFIRM_ASKING, CONFIRM_KEPT, CONFIRM_REVERTED } confirm_state_t;
typedef enum {
    CONFIRM_REASON_NONE, CONFIRM_REASON_TIMEOUT, CONFIRM_REASON_RESTARTED, CONFIRM_REASON_DIGITS, CONFIRM_REASON_MISSES,
    CONFIRM_REASON_USER, CONFIRM_REASON_CALIBRATION
} confirm_reason_t;
typedef enum { CONFIRM_BOOT_NOTHING, CONFIRM_BOOT_ASK, CONFIRM_BOOT_REVERT } confirm_boot_t;

#define CONFIRM_ALL_CORNERS ((uint8_t) ((1u << CONFIRM_CORNERS) - 1))

/* NVS, typed as the page's image and the probe write it; panel_config.c. */
bool panel_nvs_text_get(const char *space, const char *key, char *out, size_t size);
void panel_nvs_text_set(const char *space, const char *key, const char *value);
int panel_nvs_byte_get(const char *space, const char *key, int fallback);
void panel_nvs_byte_set(const char *space, const char *key, int value);
uint32_t panel_nvs_count_get(const char *space, const char *key);
void panel_nvs_count_set(const char *space, const char *key, uint32_t value);
void panel_nvs_erase(const char *space, const char *key);

/* panel_setup.c: a configuration as the setup line that would store it, without mac= or Wi-Fi; its length, or -1. */
int panel_setup_line(const panel_config_t *config, char *out, size_t size);
/* panel_setup.c, HW-143: whether a change to the line's field `key` asks for confirmation; an unknown key asks. */
bool panel_setup_key_confirms(const char *key);
/* panel_confirm.c: the glass is asked at once (a live proposal, or this boot's trial); the panel restarts; its LVGL
 * timer, started once the display is up; the console's `screen [ack <id> | refused <id> | share 0|1 | confirm <digits> | digits | skip]`. */
void panel_confirm_wake(void);
void panel_confirm_restart(void);
void panel_confirm_start(void);
void panel_confirm_command(char *args);
/* @req HW-196. Test builds (PANEL_CRASH_TEST) only: a trial whose source is "hang" never leaves this call, as the 86 box's display start
 * did at 12 MHz, called from display_options_boot(); every other build has none. */
#ifdef PANEL_CRASH_TEST
void panel_confirm_hang_proof(void);
#else
#define panel_confirm_hang_proof() ((void) 0)
#endif
/* panel_confirm.c: a check is on the glass; it holds lumilang's one overlay until its verdict, so nothing else opens one. */
bool panel_confirm_showing(void);
/* panel_keys.c: a board key press that reached its role; it answers a check that takes a key (confirm_ask_key). */
void panel_confirm_key(void);
/* @req HW-191. The corner a touch test waits on now, or NULL. */
const char *panel_confirm_shown(void);
/* @req HW-191. Four touches asked of the configuration in force, as the Settings row asks; three misses may derive
 * the touch setting. ESP_ERR_NOT_SUPPORTED without a touch or a stored configuration, ESP_ERR_INVALID_STATE while one is asked. */
esp_err_t panel_touch_test(void);
bool panel_touch_test_available(void);
#define TOUCH_TEST_VERB "sys.touchtest"   /* the Settings row's tap */
bool panel_touch_test_event(const char *verb);
/* panel_setup_mqtt.c: a verdict waiting for up/setup is said if the broker is bound. */
void panel_setup_mqtt_connected(void);

/* The one way a board setting changes: keeps the last confirmed configuration (not while a proposal is on trial),
 * puts the new one on trial and stores it. `live`: it is on the glass already, so the asking starts now. */
esp_err_t panel_settings_propose(const panel_config_t *config, const char *source, bool live);
/* A live change already on the glass and not stored (a rotation): the glass is asked now; kept calls keep(), anything
 * else undo(). Nothing persists before keep(), so a restart reverts it too, and the next boot reports that once. */
esp_err_t panel_settings_try(const panel_config_t *tried, const char *source, void (*keep)(void), void (*undo)(void));
/* panel_confirm.c: an applied rotation (HW-70) kept only once the glass confirms it, else the last committed one back. */
esp_err_t panel_orient_confirm(const char *source);
/* `setup restore`: on trial, reports it reverted by the person and cancels it; otherwise proposes the previous
 * configuration. 0, or the error. */
esp_err_t screen_confirm_restore(char *id, size_t size);

/* A change the panel made itself (an e-paper strike's fallback): a configuration kept before it stays kept. */
void screen_confirm_carry(const panel_config_t *before);
/* The host OS, a bench that wrote its own board into NVS: nobody is at its glass, so that board counts as kept. */
void screen_confirm_bench_kept(void);
/* Early in app_main: a configuration no kept verdict confirmed goes on trial (the first boot after an install), then a
 * boot on trial is counted and wakes the asking; a second boot of one reverts here and restarts. */
confirm_boot_t screen_confirm_boot(void);
confirm_boot_t confirm_boot_step(bool pending, int boots);

typedef struct {
    int width, height, target;
    bool round;
    int dpi, rotation;
} confirm_geometry_t;

/* One press during a touch test, as evidence a server can check for plausibility: when its target appeared, when the
 * finger went down and up (ms since asking), the controller's own point before mirror and swap (-1: unknown), the
 * point the UI received, the strength (-1: not reported), the corner shown and whether it hit. */
typedef struct {
    uint16_t shown_ms, down_ms, up_ms;
    int16_t raw_x, raw_y, x, y, strength;
    uint8_t shown, hit;
} confirm_touch_t;

/* The panel's own counts over the test: frames drawn, touch samples the controller answered, reads that failed. */
typedef struct {
    uint32_t frames, touch_samples, touch_errors;
} confirm_counters_t;

typedef struct {
    confirm_input_t input;
    confirm_state_t state;
    confirm_reason_t reason;
    uint8_t reached;              /* a bit per corner */
    uint8_t order[CONFIRM_CORNERS];   /* the corners in the random order they are first shown */
    uint8_t aim;                  /* the index in `order` of the corner shown */
    int step;                     /* how many corners were touched */
    int misses;
    int64_t deadline_ms;
    uint8_t seconds;              /* the time this test gives: screen_confirm_window() when it began */
    char digits[3];
    int wrong_digits;
    int elapsed_ms;               /* from asking to the verdict; 0 when unknown (a restart) */
    int64_t started_ms;
    confirm_geometry_t geometry;  /* the screen the targets were laid out on */
    uint16_t shown_ms;            /* when the target shown now appeared */
    confirm_counters_t counters;  /* over the test, set at the verdict */
    confirm_touch_t touches[CONFIRM_TOUCHES_MAX];
    int touch_count, touches_dropped;
    bool later;                   /* @req HW-144: a change after the first setup: any key press keeps it */
    bool fitting;                 /* @req HW-40: unfitted resistive touch: the press made is the shown corner's tap */
    bool refits;                  /* @req HW-280: three misses on a fit another firmware made ask the four taps instead of reverting */
    int fit[5];                   /* what the four taps fitted, tcal's numbers, once kept */
} confirm_ask_t;

/* CONFIRM_FIRST_SECONDS until a setup has been kept on this panel, CONFIRM_SECONDS from then on. */
int screen_confirm_window(void);
/* `shuffle` picks the order the corners are shown in: one at a time, so a mirrored or swapped touch lands outside the
 * one shown and is a miss, where four targets at once would each be found by some corner. */
void confirm_ask_begin(confirm_ask_t *ask, confirm_input_t input, int64_t now_ms, const char *digits, uint32_t shuffle);
/* The corner shown now, or CONFIRM_CORNERS when none is. In the header with the two below so that the picture
 * (confirm_pattern.c, drawn by a host test with no NVS) and the judge of a touch share one definition. */
static inline confirm_corner_t confirm_ask_target(const confirm_ask_t *ask)
{
    return ask->input == CONFIRM_TOUCH && ask->state == CONFIRM_ASKING && ask->step < CONFIRM_CORNERS
         ? (confirm_corner_t) ask->order[ask->aim] : CONFIRM_CORNERS;
}
/* A press at (x, y), kept as evidence: the corner it reached, or -1 for a miss (CONFIRM_MISSES of them fail the test); a miss moves the target on. */
int confirm_ask_touch(confirm_ask_t *ask, int x, int y, const confirm_geometry_t *geometry, int64_t now_ms);
/* The controller's own point and strength for the press just kept, where the port knows them. */
void confirm_ask_raw(confirm_ask_t *ask, int raw_x, int raw_y, int strength);
/* The press lifted: when goes with it. */
void confirm_ask_release(confirm_ask_t *ask, int64_t now_ms);
/* esp_lcd_touch's software mirror then swap, undone: the controller's point for a mapped one. */
void confirm_touch_unmap(bool swap_xy, bool mirror_x, bool mirror_y, int x_max, int y_max, int *x, int *y);
/* @req HW-191. The one setting of the touch-only keys (swap 4, mirror x 2, mirror y 1) that reads every press inside the square it
 * was shown on, from the raw points; false when none does or several do, *setting then meaningless. `config` is the one the test ran on. */
bool confirm_ask_solve_touch(const confirm_ask_t *ask, const panel_config_t *config, unsigned *setting);
/* @req HW-40. An XPT2046 configured without a usable tcal= is fitted by the test; confirm_ask_fitting() after begin. */
bool confirm_needs_fit(const panel_config_t *config);
void confirm_ask_fitting(confirm_ask_t *ask);
/* @req HW-280. The trial of a first setup whose tcal= came with it (the probe's, the page's line): a bad one never blocks. */
bool confirm_may_refit(const panel_config_t *config);
void confirm_ask_refits(confirm_ask_t *ask);
/* All four taps of a fitting test, in tap order: the point shown and the counts read; false until then. */
bool confirm_ask_taps(const confirm_ask_t *ask, int x[CONFIRM_CORNERS], int y[CONFIRM_CORNERS],
                      int raw_x[CONFIRM_CORNERS], int raw_y[CONFIRM_CORNERS]);
/* The fit they made keeps the test (stored as tcal with the configuration); NULL reverts it, reason calibration. */
void confirm_ask_fitted(confirm_ask_t *ask, const int *fit);
/* "Picture right, touch wrong": the touch test goes on as the digits test, its presses kept. */
void confirm_ask_switch_digits(confirm_ask_t *ask);
/* A lab bench answered for the glass: kept, input bench. */
void confirm_ask_bench(confirm_ask_t *ask);
/* A key keeps a keys test, and a later change under any test but a fitting one (reported as a button). */
void confirm_ask_key(confirm_ask_t *ask);
/* @req HW-106. The person keeps the configuration without a verdict from the glass. */
void confirm_ask_skip(confirm_ask_t *ask);
/* A right code is also accepted on a board with keys, and then the input is digits. */
bool confirm_ask_digits(confirm_ask_t *ask, const char *typed);
void confirm_ask_tick(confirm_ask_t *ask, int64_t now_ms);
/* 0 when time is up or the ask has no deadline. */
int confirm_seconds_left(const confirm_ask_t *ask, int64_t now_ms);

/* A corner target's square: 10 mm, at most a quarter of the short side; on round glass on the diagonals at 72 % of the
 * radius, inside the rim, so both axes still differ. */
static inline int confirm_target_pixels(int dpi, int width, int height)
{
    int pixels = (CONFIRM_TARGET_MILLIMETRES * dpi * 10 + 253) / 254;   /* rounded up: a minimum, as TOUCH.md says */
    int most = (width < height ? width : height) / 4;
    return pixels < most ? pixels : most;
}

static inline void confirm_corner_box(const confirm_geometry_t *geometry, confirm_corner_t corner, int *x, int *y)
{
    int target = geometry->target;
    int left = 0, top = 0, right = geometry->width - target, bottom = geometry->height - target;
    if (geometry->round) {
        int radius = (geometry->width < geometry->height ? geometry->width : geometry->height) / 2;
        int along = radius * 72 / 100 * 7071 / 10000;   /* 72 % of the radius, on the 45 degree diagonal */
        left = geometry->width / 2 - along - target / 2;
        top = geometry->height / 2 - along - target / 2;
        right = geometry->width / 2 + along - target / 2;
        bottom = geometry->height / 2 + along - target / 2;
    }
    *x = corner == CONFIRM_TOP_LEFT || corner == CONFIRM_BOTTOM_LEFT ? left : right;
    *y = corner == CONFIRM_TOP_LEFT || corner == CONFIRM_TOP_RIGHT ? top : bottom;
}
const char *confirm_corner_name(confirm_corner_t corner);
const char *confirm_input_name(confirm_input_t input);
const char *confirm_reason_name(confirm_reason_t reason);

/* The glass answered: kept ends the trial; reverted puts the last confirmed configuration back and restarts.
 * Either way a report is queued unless sharing is off. */
void screen_confirm_verdict(const confirm_ask_t *ask);
/* @req UI-119. `hook` runs once a stored proposal is kept, in the verdict's task: the Display screen's test opens again. */
void screen_confirm_on_kept(void (*hook)(void));
/* The input the glass was asked with, kept for a report written after a restart. */
void screen_confirm_asking(confirm_input_t input);

typedef struct {
    const char *id, *config, *source, *firmware;
    const char *panel;            /* this panel's random id, never its MAC: links its reports, nothing else */
    uint32_t dropped;             /* reports dropped before this one, carried so the service counts them */
} confirm_report_t;
/* The queued body, without record or client; its length, or -1. */
int confirm_report_json(char *out, size_t size, const confirm_report_t *report, const confirm_ask_t *ask);
/* What a sender posts: the queued body with `record` (raw JSON, or null) and `client`; its length, or -1. */
int confirm_report_body(char *out, size_t size, const char *queued, const char *record, const char *client_kind);

/* @req DEV-29. confirm=skip (NVS prefs/confirm, absent: ask): a proposal, a restore and an install are kept untried. */
bool screen_confirm_skipping(void);
void screen_confirm_skip(bool on);

/* Sharing (NVS prefs/share, absent: on). Off empties the queue. */
bool screen_confirm_sharing(void);
void screen_confirm_share(bool on);
/* The queue, oldest first: `visit` (NULL: only count) gets each body; false stops. Returns how many it visited. */
int screen_confirm_queued(bool (*visit)(const char *body, void *context), void *context);
bool screen_confirm_acknowledge(const char *id);
/* A report the service refused for good: removed and counted as dropped. */
void screen_confirm_refused(const char *id);
void screen_confirm_queue_push(const char *body);
