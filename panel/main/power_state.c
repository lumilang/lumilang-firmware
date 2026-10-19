/* @req PWR-1 @req PWR-2 @req PWR-7 */
#include "power_state.h"
#include "power_battery.h"

#include <string.h>

#define POWER_RECORD_MAGIC 0x50575231u

static bool before(uint32_t now_ms, uint32_t deadline_ms)
{
    return (int32_t) (now_ms - deadline_ms) < 0;
}

bool power_wake_begin(power_state_t *state, power_mode_t mode, power_wake_t wake, uint32_t awake_max_seconds, uint32_t now_ms)
{
    memset(state, 0, sizeof *state);
    state->mode = mode;
    state->awake_since_ms = now_ms;
    state->awake_max_ms = (awake_max_seconds ? awake_max_seconds : POWER_AWAKE_MAX_DEFAULT_SECONDS) * 1000u;
    if (wake == POWER_WAKE_FIRST) power_lease_take(state, POWER_LEASE_STARTUP, now_ms);
    if (wake == POWER_WAKE_KEY) power_lease_take(state, POWER_LEASE_INTERACTION, now_ms);
    return wake == POWER_WAKE_KEY;
}

void power_work_done(power_state_t *state)
{
    state->work_done = true;
    state->leases &= ~POWER_LEASE_STARTUP;
}

static int lease_slot(uint32_t lease)
{
    for (int slot = 0; slot < POWER_LEASE_COUNT; slot++)
        if (lease == 1u << slot) return slot;
    return -1;
}

uint32_t power_lease_bound_seconds(uint32_t lease)
{
    static const uint32_t bounds[POWER_LEASE_COUNT] = { 600, 300, 60, 600, 1800, POWER_HOLD_MAX_SECONDS, 20, 45 };
    int slot = lease_slot(lease);
    return slot < 0 ? 0 : bounds[slot];
}

void power_lease_take(power_state_t *state, uint32_t lease, uint32_t now_ms)
{
    int slot = lease_slot(lease);
    if (slot < 0) return;
    state->leases |= lease;
    state->lease_until_ms[slot] = now_ms + power_lease_bound_seconds(lease) * 1000u;
}

void power_lease_release(power_state_t *state, uint32_t lease)
{
    state->leases &= ~lease;
}

void power_hold_request(power_state_t *state, uint32_t seconds, uint32_t now_ms)
{
    if (seconds > POWER_HOLD_MAX_SECONDS) seconds = POWER_HOLD_MAX_SECONDS;
    state->leases |= POWER_LEASE_HOLD_REQUEST;
    state->lease_until_ms[lease_slot(POWER_LEASE_HOLD_REQUEST)] = now_ms + seconds * 1000u;
}

bool power_key_pressed(power_state_t *state, uint32_t now_ms)
{
    int slot = lease_slot(POWER_LEASE_INTERACTION);
    if (!(state->leases & POWER_LEASE_INTERACTION) || !before(now_ms, state->lease_until_ms[slot])) return false;
    power_lease_take(state, POWER_LEASE_INTERACTION, now_ms);
    return true;
}

power_decision_t power_decide(power_state_t *state, uint32_t now_ms)
{
    for (int slot = 0; slot < POWER_LEASE_COUNT; slot++)
        if ((state->leases & (1u << slot)) && !before(now_ms, state->lease_until_ms[slot])) state->leases &= ~(1u << slot);
    if (state->mode == POWER_MODE_OFF || state->leases) return POWER_STAY;
    if (state->work_done) return POWER_SLEEP;
    return before(now_ms, state->awake_since_ms + state->awake_max_ms) ? POWER_STAY : POWER_SLEEP_FORCED;
}

void power_gate_begin(power_gate_t *gate, bool sleeper, power_wake_t wake, bool has_credentials, uint32_t now_ms)
{
    bool person_or_first = wake != POWER_WAKE_TIMER;
    gate->closed = sleeper && (!person_or_first || has_credentials);
    gate->bounded = person_or_first;
    gate->deadline_ms = now_ms + POWER_GATE_DEADLINE_SECONDS * 1000u;
}

static bool gate_open(power_gate_t *gate)
{
    bool was_closed = gate->closed;
    gate->closed = false;
    return was_closed;
}

bool power_gate_step(power_gate_t *gate, bool retained, uint32_t now_ms)
{
    if (!retained && !(gate->bounded && !before(now_ms, gate->deadline_ms))) return false;
    return gate_open(gate);
}

bool power_gate_press(power_gate_t *gate, bool wake_key)
{
    return !wake_key && gate_open(gate);
}

uint32_t power_clamp_interval(power_mode_t mode, uint32_t seconds)
{
    uint32_t floor_seconds = mode == POWER_MODE_LIGHT ? POWER_INTERVAL_LIGHT_MIN_SECONDS : POWER_INTERVAL_DEEP_MIN_SECONDS;
    if (seconds < floor_seconds) return floor_seconds;
    return seconds > POWER_INTERVAL_MAX_SECONDS ? POWER_INTERVAL_MAX_SECONDS : seconds;
}

uint32_t power_clamp_every(uint32_t wakes)
{
    if (wakes < 1) return 1;
    return wakes > POWER_EVERY_MAX ? POWER_EVERY_MAX : wakes;
}

uint32_t power_clamp_update_check(uint32_t seconds)
{
    if (seconds < POWER_UPDATE_CHECK_MIN_SECONDS) return POWER_UPDATE_CHECK_MIN_SECONDS;
    return seconds > POWER_INTERVAL_MAX_SECONDS ? POWER_INTERVAL_MAX_SECONDS : seconds;
}

uint32_t power_backoff_seconds(uint32_t interval_seconds, uint32_t failures)
{
    return interval_seconds * (failures == 0 ? 1u : failures == 1 ? 2u : 4u);
}

uint32_t power_spread_seconds(uint32_t seconds, uint32_t spread)
{
    if (spread > 1000) spread = 1000;
    return (uint32_t) ((uint64_t) seconds * (900u + spread / 5u) / 1000u);
}

uint32_t power_wake_keys(power_chip_t chip, const int keys[POWER_KEY_SLOTS])
{
    int highest = chip == POWER_CHIP_ESP32S3 ? 21 : chip == POWER_CHIP_ESP32C3 ? 5 : -1;
    uint32_t mask = 0;
    for (int slot = 0; slot < POWER_KEY_SLOTS; slot++)
        if (keys[slot] >= 0 && keys[slot] <= highest) mask |= 1u << keys[slot];
    return mask;
}

static uint32_t saturating_sum(uint32_t base, uint32_t extra)
{
    return base + extra < base ? UINT32_MAX : base + extra;
}

static uint32_t checksum_of(const power_record_t *record)
{
    uint32_t crc = 0xFFFFFFFFu;
    const uint8_t *bytes = (const uint8_t *) record;
    for (size_t index = 0; index < offsetof(power_record_t, checksum); index++) {
        crc ^= bytes[index];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void power_record_seal(power_record_t *record)
{
    record->magic = POWER_RECORD_MAGIC;
    record->checksum = checksum_of(record);
}

bool power_record_valid(const power_record_t *record)
{
    return record->magic == POWER_RECORD_MAGIC && record->version == POWER_RECORD_VERSION && record->checksum == checksum_of(record);
}

void power_record_reset(power_record_t *record)
{
    memset(record, 0, sizeof *record);
    record->version = POWER_RECORD_VERSION;
    record->seconds_since_update_check = UINT32_MAX;
    power_record_seal(record);
}

power_refresh_t power_refresh_choose(const power_record_t *record, uint32_t hash, bool controller_holds_image)
{
    if (!record->glass_known) return POWER_REFRESH_FULL;
    if (record->glass_hash == hash) return POWER_REFRESH_NONE;
    if (!controller_holds_image || record->partials_since_full >= POWER_PARTIALS_PER_FULL ||
        record->seconds_since_full >= POWER_FULL_AGE_SECONDS)
        return POWER_REFRESH_FULL;
    return POWER_REFRESH_PARTIAL;
}

bool power_update_check_due(const power_record_t *record, uint32_t interval_seconds)
{
    uint64_t wait = (uint64_t) interval_seconds << (record->update_failures < 3 ? record->update_failures : 3);
    if (wait > POWER_INTERVAL_MAX_SECONDS && interval_seconds <= POWER_INTERVAL_MAX_SECONDS) wait = POWER_INTERVAL_MAX_SECONDS;
    return record->seconds_since_update_check >= wait;
}

void power_record_update_checked(power_record_t *record)
{
    record->seconds_since_update_check = 0;
    record->update_failures = 0;
    power_record_seal(record);
}

void power_record_update_failed(power_record_t *record)
{
    record->seconds_since_update_check = 0;
    if (record->update_failures < UINT8_MAX) record->update_failures++;
    power_record_seal(record);
}

bool power_transfer_stalled(uint32_t last_progress_ms, uint32_t now_ms)
{
    return now_ms - last_progress_ms > POWER_TRANSFER_STALL_MS;
}

bool power_probation_over(bool unconfirmed, power_decision_t decision)
{
    return unconfirmed && decision != POWER_STAY;
}

power_update_t power_update_decide(const power_record_t *record, uint32_t interval_seconds, bool unconfirmed,
                                   bool has_battery, uint8_t battery_percent)
{
    if (unconfirmed) return POWER_UPDATE_CHECK;
    if (!power_update_check_due(record, interval_seconds)) return POWER_UPDATE_NONE;
    return has_battery && battery_percent < POWER_BATTERY_UPDATE_MIN_PERCENT ? POWER_UPDATE_LOW_BATTERY : POWER_UPDATE_CHECK;
}

void power_record_drawn(power_record_t *record, power_refresh_t kind, uint32_t hash)
{
    if (kind == POWER_REFRESH_NONE) return;
    record->glass_known = 1;
    record->glass_hash = hash;
    if (kind == POWER_REFRESH_FULL) {
        record->partials_since_full = 0;
        record->seconds_since_full = 0;
    } else {
        record->partials_since_full++;
    }
    power_record_seal(record);
}

void power_record_wake_end(power_record_t *record, uint32_t seconds, bool wake_failed)
{
    record->seconds_since_full = saturating_sum(record->seconds_since_full, seconds);
    record->seconds_since_update_check = saturating_sum(record->seconds_since_update_check, seconds);
    record->sequence++;
    if (!wake_failed) record->failures = 0;
    else if (record->failures < UINT8_MAX) record->failures++;
    power_record_seal(record);
}
