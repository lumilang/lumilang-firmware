#pragma once
/*
 * When a battery panel may sleep, what it keeps across deep sleep and which keys can wake it.
 * Pure logic, no IDF: panel/test/test_power_state.c asks it with cc. Entering sleep is not here.
 * @req PWR-1 @req PWR-2 @req PWR-7
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { POWER_MODE_OFF, POWER_MODE_LIGHT, POWER_MODE_DEEP } power_mode_t;
typedef enum { POWER_WAKE_FIRST, POWER_WAKE_TIMER, POWER_WAKE_KEY } power_wake_t;
typedef enum { POWER_STAY, POWER_SLEEP, POWER_SLEEP_FORCED } power_decision_t;
typedef enum { POWER_REFRESH_NONE, POWER_REFRESH_PARTIAL, POWER_REFRESH_FULL } power_refresh_t;

/* One bit each, in the order of power_lease_bound_seconds(); sleep begins when none is set. */
enum {
    POWER_LEASE_UNCONFIRMED_IMAGE = 1u << 0,   /* 10 min: an image not yet confirmed rolls back on purpose after it */
    POWER_LEASE_TRANSFER = 1u << 1,            /* 5 min; taking it again on progress renews it */
    POWER_LEASE_SETUP_SCREEN = 1u << 2,        /* a board-settings trial and its refresh, 60 s */
    POWER_LEASE_CHARACTERISATION = 1u << 3,    /* 10 min */
    POWER_LEASE_CONSOLE = 1u << 4,             /* 30 min */
    POWER_LEASE_HOLD_REQUEST = 1u << 5,        /* a tool asked: stay awake, at most 30 min */
    POWER_LEASE_INTERACTION = 1u << 6,         /* a key wake: keys work until 20 s idle */
    POWER_LEASE_STARTUP = 1u << 7,             /* first boot, power-on or boot after an update: 45 s, released when the work is done */
};
#define POWER_LEASE_COUNT 8

#define POWER_AWAKE_MAX_DEFAULT_SECONDS 90
#define POWER_HOLD_MAX_SECONDS 1800
#define POWER_UPDATE_CHECK_DEFAULT_SECONDS 3600
#define POWER_UPDATE_CHECK_MIN_SECONDS 300
#define POWER_RECORD_VERSION 4
#define POWER_INTERVAL_DEEP_MIN_SECONDS 60
#define POWER_INTERVAL_LIGHT_MIN_SECONDS 10
#define POWER_INTERVAL_MAX_SECONDS 86400
#define POWER_EVERY_MAX 100
#define POWER_PARTIALS_PER_FULL 10
#define POWER_FULL_AGE_SECONDS 86400
#define POWER_KEY_SLOTS 6

typedef struct {
    power_mode_t mode;
    uint32_t leases;
    uint32_t awake_since_ms;
    uint32_t awake_max_ms;
    bool work_done;
    uint32_t lease_until_ms[POWER_LEASE_COUNT];
} power_state_t;

/* awake_max_seconds 0 takes the default. A first wake holds the startup lease; a key wake holds the interaction lease and
 * returns true: the key that woke the panel is consumed (UI-13), not delivered. */
bool power_wake_begin(power_state_t *state, power_mode_t mode, power_wake_t wake, uint32_t awake_max_seconds, uint32_t now_ms);
/* The wake's own work (connect, subscribe, render, publish) is finished; until then awake_max bounds it. It also ends the
 * startup lease: that lease has no other reason to outlast the work. */
void power_work_done(power_state_t *state);
uint32_t power_lease_bound_seconds(uint32_t lease);
/* Takes or renews one lease until its bound from now. */
void power_lease_take(power_state_t *state, uint32_t lease, uint32_t now_ms);
void power_lease_release(power_state_t *state, uint32_t lease);
/* A tool's `hold`: the lease lasts seconds, capped at POWER_HOLD_MAX_SECONDS. */
void power_hold_request(power_state_t *state, uint32_t seconds, uint32_t now_ms);
/* A key pressed while the window is open renews it; false when no window is open (the press is a wake or late). */
bool power_key_pressed(power_state_t *state, uint32_t now_ms);
/* Ends expired leases, then decides. Mode off never sleeps. While the wake's work is unfinished awake_max forces sleep;
 * once done, any lease still held keeps the panel awake until its own bound. */
power_decision_t power_decide(power_state_t *state, uint32_t now_ms);

/* The first-paint gate: a sleeper sends no frame until the retained screen is in, so a woken panel never shows a
 * placeholder the document then replaces. A timer wake waits for the screen alone (the awake budget ends it); a key or a
 * first wake that has stored credentials also opens by a deadline, so a person is not left with a dead glass. */
#define POWER_GATE_DEADLINE_SECONDS 20
typedef struct {
    bool closed;
    bool bounded;
    uint32_t deadline_ms;
} power_gate_t;
void power_gate_begin(power_gate_t *gate, bool sleeper, power_wake_t wake, bool has_credentials, uint32_t now_ms);
/* Opens the gate when the retained screen is in or its deadline passed; true only at the moment it opens. */
bool power_gate_step(power_gate_t *gate, bool retained, uint32_t now_ms);
/* A key went down: it opens the gate at once unless it is the press that woke the panel. True only at the moment it opens. */
bool power_gate_press(power_gate_t *gate, bool wake_key);
/* A wake from deep sleep with no screen loaded yet: the blank frame behind an open gate would wipe the kept image. @req UI-210 */
bool power_wake_keeps_glass(power_wake_t wake, bool screen_up);

uint32_t power_clamp_interval(power_mode_t mode, uint32_t seconds);
uint32_t power_clamp_every(uint32_t wakes);
uint32_t power_clamp_update_check(uint32_t seconds);
/* Sleep length after `failures` consecutive failed wakes: 1x, 2x, then 4x the interval. */
uint32_t power_backoff_seconds(uint32_t interval_seconds, uint32_t failures);
/* +-10 % of the interval; spread is 0..1000 (a random draw), 500 keeps the interval. */
uint32_t power_spread_seconds(uint32_t seconds, uint32_t spread);

/* Kept in RTC memory across deep sleep; the checksum covers every byte before it; another version is invalid. */
typedef struct {
    uint32_t magic;
    uint32_t glass_hash;
    uint64_t document_hash;   /* FNV-1a 64 of the retained document and state the glass was built from; 0: not known */
    uint64_t state_hash;
    uint32_t revision;
    uint32_t config_revision;
    uint32_t sequence;
    uint32_t seconds_since_full;
    uint32_t seconds_since_update_check;
    uint8_t partials_since_full;   /* at most POWER_PARTIALS_PER_FULL: then a full */
    uint8_t version;
    uint8_t glass_known;
    uint8_t wakes_since_battery;
    uint8_t battery_band;
    uint8_t failures;
    uint8_t update_failures;     /* update checks in a row that did not reach the update source: each doubles the wait, three times */
    uint8_t wifi_channel;
    uint8_t wifi_access_point[6];
    uint8_t battery_level;       /* @req UI-125: the glass's g.batt.level, POWER_RECORD_NO_LEVEL none, POWER_RECORD_UNREAD unread */
    uint8_t battery_facts;       /* its state, alert and est; POWER_RECORD_BATTERY_MISSED: a read since found no cell */
    uint32_t checksum;
} power_record_t;

#define POWER_RECORD_NO_LEVEL 0xFF            /* panel_globals.h's PANEL_BATTERY_NONE */
#define POWER_RECORD_UNREAD 0xFE              /* and its PANEL_BATTERY_UNREAD: the glass reads no battery key */
#define POWER_RECORD_BATTERY_MISSED 0x80

void power_record_reset(power_record_t *record);
void power_record_seal(power_record_t *record);
bool power_record_valid(const power_record_t *record);
/* What the glass needs for `hash`. Full when the glass is unknown, the controller lost its old image, ten partials
 * have passed or a day has; none when the hash is the one on the glass. */
power_refresh_t power_refresh_choose(const power_record_t *record, uint32_t hash, bool controller_holds_image);
/* An update check is due when the last is as old as interval_seconds, or none was made; independent of the wake rhythm.
 * Each failed one in a row doubles the wait (three times at most, one day at most). */
bool power_update_check_due(const power_record_t *record, uint32_t interval_seconds);
void power_record_update_checked(power_record_t *record);
void power_record_update_failed(power_record_t *record);

#define POWER_TRANSFER_STALL_MS 120000
/* A transfer that has reported nothing for two minutes is let go, and its lease with it. */
bool power_transfer_stalled(uint32_t last_progress_ms, uint32_t now_ms);
/* An image still unconfirmed when the panel is let sleep has had its 10 minutes: it is refused and rolled back. */
bool power_probation_over(bool unconfirmed, power_decision_t decision);

typedef enum { POWER_UPDATE_NONE, POWER_UPDATE_CHECK, POWER_UPDATE_LOW_BATTERY } power_update_t;
/* Whether this wake looks for a newer image. An unconfirmed image must reach the update source whatever the hour;
 * below the rest floor a due check is refused. */
power_update_t power_update_decide(const power_record_t *record, uint32_t interval_seconds, bool unconfirmed,
                                   bool has_battery, uint8_t battery_percent);
void power_record_drawn(power_record_t *record, power_refresh_t kind, uint32_t hash);
/* A wake ended: time asleep counts toward the daily full refresh; a failed wake raises the backoff, a good one clears it. */
void power_record_wake_end(power_record_t *record, uint32_t seconds, bool wake_failed);
