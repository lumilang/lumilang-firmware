/* @req PWR-1 @req PWR-2 @req PWR-7
 *
 *     cc -Wall -Wextra -Werror -o test_power_state test_power_state.c ../main/power_state.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "power_battery.h"
#include "power_state.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static power_state_t begin(power_mode_t mode, power_wake_t wake, uint32_t now_ms)
{
    power_state_t state;
    power_wake_begin(&state, mode, wake, 0, now_ms);
    return state;
}

static void states_and_leases(void)
{
    power_state_t state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 1000);
    ok(power_decide(&state, 1000) == POWER_STAY, "the wake's own work is not finished: stay");
    power_work_done(&state);
    ok(power_decide(&state, 1000) == POWER_SLEEP, "work done and no lease: sleep");
    uint32_t leases[] = { POWER_LEASE_UNCONFIRMED_IMAGE, POWER_LEASE_TRANSFER, POWER_LEASE_SETUP_SCREEN,
                          POWER_LEASE_CHARACTERISATION, POWER_LEASE_CONSOLE };
    for (unsigned index = 0; index < sizeof leases / sizeof leases[0]; index++) {
        power_lease_take(&state, leases[index], 2000);
        ok(power_decide(&state, 3000) == POWER_STAY, "a held lease keeps the panel awake");
        power_lease_release(&state, leases[index]);
        ok(power_decide(&state, 3000) == POWER_SLEEP, "the last release lets it sleep");
    }
    power_lease_take(&state, POWER_LEASE_TRANSFER, 2000);
    power_lease_take(&state, POWER_LEASE_CONSOLE, 2000);
    power_lease_release(&state, POWER_LEASE_TRANSFER);
    ok(power_decide(&state, 3000) == POWER_STAY, "one lease released, another still holds");
    ok(power_lease_bound_seconds(POWER_LEASE_TRANSFER) == 300 && power_lease_bound_seconds(POWER_LEASE_UNCONFIRMED_IMAGE) == 600 &&
       power_lease_bound_seconds(POWER_LEASE_SETUP_SCREEN) == 60 && power_lease_bound_seconds(POWER_LEASE_INTERACTION) == 20 &&
       power_lease_bound_seconds(POWER_LEASE_STARTUP) == 45 && power_lease_bound_seconds(3) == 0, "the bounds are the registered ones, and a pair of bits has none");

    state = begin(POWER_MODE_OFF, POWER_WAKE_TIMER, 0);
    power_work_done(&state);
    ok(power_decide(&state, 0) == POWER_STAY && power_decide(&state, 100000000u) == POWER_STAY, "mode off never sleeps");
    state = begin(POWER_MODE_LIGHT, POWER_WAKE_TIMER, 0);
    power_work_done(&state);
    ok(power_decide(&state, 0) == POWER_SLEEP, "light sleep decides like deep sleep");
}

static void lease_bounds(void)
{
    power_state_t state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 5000);
    power_work_done(&state);
    power_lease_take(&state, POWER_LEASE_TRANSFER, 5000);
    ok(power_decide(&state, 5000 + 299999) == POWER_STAY, "a transfer holds for 5 minutes");
    ok(power_decide(&state, 5000 + 300000) == POWER_SLEEP, "and ends at its bound");
    power_lease_take(&state, POWER_LEASE_TRANSFER, 5000);
    power_lease_take(&state, POWER_LEASE_TRANSFER, 5000 + 200000);
    ok(power_decide(&state, 5000 + 499999) == POWER_STAY, "progress renews the transfer lease");
    power_lease_take(&state, POWER_LEASE_UNCONFIRMED_IMAGE, 0);
    ok(power_decide(&state, 599999) == POWER_STAY && power_decide(&state, 600000) == POWER_SLEEP, "an unconfirmed image holds 10 minutes");
    power_lease_take(&state, POWER_LEASE_SETUP_SCREEN, 0);
    ok(power_decide(&state, 59999) == POWER_STAY && power_decide(&state, 60000) == POWER_SLEEP, "a trial holds 60 s");
}

static void awake_cap(void)
{
    power_state_t state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 5000);
    ok(power_decide(&state, 5000 + 89999) == POWER_STAY, "work under 90 s stays");
    ok(power_decide(&state, 5000 + 90000) == POWER_SLEEP_FORCED, "work still unfinished at 90 s is forced to sleep");
    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_TIMER, 30, 0);
    ok(power_decide(&state, 30000) == POWER_SLEEP_FORCED, "a configured cap of 30 s applies");
    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_TIMER, 0, 0xFFFFFF00u);
    ok(power_decide(&state, 0xFFFFFF00u + 1000) == POWER_STAY, "the clock wrapping inside the cap stays");
    ok(power_decide(&state, 0xFFFFFF00u + 90000) == POWER_SLEEP_FORCED, "the clock wrapped, the cap still fires");
    power_lease_take(&state, POWER_LEASE_TRANSFER, 0xFFFFFF00u);
    ok(power_decide(&state, 0xFFFFFF00u + 90000) == POWER_STAY, "a lease outlasts the cap up to its own bound");
}

static void startup_and_hold(void)
{
    power_state_t state;
    ok(!power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_FIRST, 0, 0), "a first wake consumes no key");
    power_work_done(&state);
    ok(power_decide(&state, 0) == POWER_SLEEP, "a first boot whose work is done sleeps: nothing else holds it");
    state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 0);
    power_work_done(&state);
    power_hold_request(&state, 100000, 0);
    ok(state.lease_until_ms[5] == POWER_HOLD_MAX_SECONDS * 1000u, "a hold is capped at 30 minutes");
    power_lease_release(&state, POWER_LEASE_HOLD_REQUEST);
    power_hold_request(&state, 40, 0);
    ok(power_decide(&state, 39999) == POWER_STAY, "a hold keeps the panel awake");
    ok(power_decide(&state, 40000) == POWER_SLEEP, "and ends on its own");
}

static void interaction_window(void)
{
    power_state_t state;
    ok(power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_KEY, 3600, 1000), "the waking key is consumed");
    power_work_done(&state);
    ok(power_decide(&state, 1000 + 19999) == POWER_STAY, "the window holds the panel for 20 s");
    ok(power_key_pressed(&state, 1000 + 15000), "a key inside the window is delivered");
    ok(power_decide(&state, 1000 + 34999) == POWER_STAY, "and renews it");
    ok(power_decide(&state, 1000 + 35000) == POWER_SLEEP, "20 s idle ends the window");
    ok(!power_key_pressed(&state, 1000 + 36000), "a key after the window is not an interaction");
    state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 0);
    ok(!power_key_pressed(&state, 10), "a timer wake has no window");
    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_KEY, 3600, 0);
    power_work_done(&state);
    bool kept = true;
    for (uint32_t at = 100; at <= 12000; at += 100) kept = kept && power_key_pressed(&state, at);   /* the 10 s settings hold, polled */
    ok(kept && power_decide(&state, 12000 + 19999) == POWER_STAY, "a key held down renews the window at every poll, past 20 s");
    ok(power_decide(&state, 12000 + 20000) == POWER_SLEEP, "and 20 s after it is let go the panel may sleep");
}

static void clamps(void)
{
    ok(power_clamp_interval(POWER_MODE_DEEP, 0) == 60, "deep interval floor is 60 s");
    ok(power_clamp_interval(POWER_MODE_DEEP, 59) == 60, "59 s is raised");
    ok(power_clamp_interval(POWER_MODE_DEEP, 900) == 900, "900 s is kept");
    ok(power_clamp_interval(POWER_MODE_DEEP, 86401) == 86400, "a day is the ceiling");
    ok(power_clamp_interval(POWER_MODE_DEEP, 0xFFFFFFFFu) == 86400, "a huge value is the ceiling");
    ok(power_clamp_interval(POWER_MODE_LIGHT, 5) == 10, "light interval floor is 10 s");
    ok(power_clamp_interval(POWER_MODE_LIGHT, 10) == 10, "10 s is kept in light sleep");
    ok(power_clamp_update_check(0) == 300 && power_clamp_update_check(3600) == 3600 && power_clamp_update_check(999999) == 86400,
       "the update check is 300 s to a day");
    ok(power_clamp_every(0) == 1 && power_clamp_every(4) == 4 && power_clamp_every(101) == 100, "report count is 1-100");
    ok(power_backoff_seconds(900, 0) == 900 && power_backoff_seconds(900, 1) == 1800 &&
       power_backoff_seconds(900, 2) == 3600 && power_backoff_seconds(900, 200) == 3600, "backoff doubles to 4x");
    ok(power_spread_seconds(1000, 0) == 900 && power_spread_seconds(1000, 500) == 1000 &&
       power_spread_seconds(1000, 1000) == 1100 && power_spread_seconds(1000, 9999) == 1100, "jitter is +-10 %");
}

static void wake_keys(void)
{
    const int three_keys[POWER_KEY_SLOTS] = { 2, 3, 5, -1, -1, -1 };
    const int two_keys[POWER_KEY_SLOTS] = { 45, 0, -1, -1, -1, -1 };
    const int none[POWER_KEY_SLOTS] = { -1, -1, -1, -1, -1, -1 };
    const int edge[POWER_KEY_SLOTS] = { 21, 22, 6, 5, -1, 0 };
    ok(power_wake_keys(POWER_CHIP_ESP32S3, three_keys) == ((1u << 2) | (1u << 3) | (1u << 5)), "s3: keys 2, 3, 5 all wake");
    ok(power_wake_keys(POWER_CHIP_ESP32S3, two_keys) == 1u, "s3: GPIO 45 is not an RTC pin, GPIO 0 is");
    ok(power_wake_keys(POWER_CHIP_ESP32S3, none) == 0, "no key, only the timer");
    ok(power_wake_keys(POWER_CHIP_ESP32S3, edge) == ((1u << 21) | (1u << 5) | (1u << 6) | 1u), "s3: 21 wakes, 22 does not");
    ok(power_wake_keys(POWER_CHIP_ESP32C3, edge) == ((1u << 5) | 1u), "c3: 0-5 only");
    ok(power_wake_keys(POWER_CHIP_ESP32C3, three_keys) == ((1u << 2) | (1u << 3) | (1u << 5)), "c3: 2, 3, 5 wake");
    ok(power_wake_keys(POWER_CHIP_OTHER, three_keys) == 0, "an unproven chip wakes by timer only");
}

static void record(void)
{
    power_record_t record;
    memset(&record, 0xA5, sizeof record);
    ok(!power_record_valid(&record), "uninitialised RTC memory is invalid");
    memset(&record, 0, sizeof record);
    ok(!power_record_valid(&record), "zeroed memory is invalid");
    power_record_reset(&record);
    ok(power_record_valid(&record), "a reset record is valid");
    ok(power_refresh_choose(&record, 7, true) == POWER_REFRESH_FULL, "an unknown glass takes a full refresh");
    power_record_drawn(&record, POWER_REFRESH_FULL, 7);
    ok(power_record_valid(&record) && power_refresh_choose(&record, 7, true) == POWER_REFRESH_NONE, "same hash: no refresh");
    ok(power_refresh_choose(&record, 8, true) == POWER_REFRESH_PARTIAL, "a change with the old image held is partial");
    ok(power_refresh_choose(&record, 8, false) == POWER_REFRESH_FULL, "a controller that lost its image needs full");
    for (int count = 1; count <= 9; count++) power_record_drawn(&record, POWER_REFRESH_PARTIAL, 100 + count);
    ok(power_refresh_choose(&record, 1, true) == POWER_REFRESH_PARTIAL, "nine partials: the tenth is partial");
    power_record_drawn(&record, POWER_REFRESH_PARTIAL, 110);
    ok(power_refresh_choose(&record, 1, true) == POWER_REFRESH_FULL, "ten partials: full");
    power_record_drawn(&record, POWER_REFRESH_FULL, 111);
    ok(record.partials_since_full == 0 && power_refresh_choose(&record, 1, true) == POWER_REFRESH_PARTIAL, "a full resets the count");
    power_record_wake_end(&record, 86399, false);
    ok(power_refresh_choose(&record, 1, true) == POWER_REFRESH_PARTIAL, "23 h 59 m: still partial");
    power_record_wake_end(&record, 1, false);
    ok(power_refresh_choose(&record, 1, true) == POWER_REFRESH_FULL, "a day since the last full: full");
    power_record_wake_end(&record, 0xFFFFFFFFu, false);
    ok(record.seconds_since_full == 0xFFFFFFFFu, "the age saturates");

    power_record_wake_end(&record, 10, true);
    power_record_wake_end(&record, 10, true);
    ok(record.failures == 2 && power_backoff_seconds(900, record.failures) == 3600, "failures feed the backoff");
    power_record_wake_end(&record, 10, false);
    ok(record.failures == 0, "a good wake clears it");
    ok(record.sequence == 6, "each wake counts");

    power_record_drawn(&record, POWER_REFRESH_NONE, 999);
    ok(record.glass_hash == 111, "no refresh leaves the hash");
    power_record_seal(&record);
    record.wifi_access_point[3] ^= 1;
    ok(!power_record_valid(&record), "one flipped bit in the record is invalid");
    record.wifi_access_point[3] ^= 1;
    ok(power_record_valid(&record), "and valid again when restored");
    power_record_t copy = record;
    copy.checksum ^= 1;
    ok(!power_record_valid(&copy), "a flipped checksum is invalid");
    power_record_reset(&record);
    ok(power_update_check_due(&record, 3600), "a panel that never checked is due");
    power_record_update_checked(&record);
    ok(!power_update_check_due(&record, 3600), "just checked: not due");
    power_record_wake_end(&record, 900, false);
    power_record_wake_end(&record, 900, false);
    power_record_wake_end(&record, 900, false);
    ok(!power_update_check_due(&record, 3600), "three 15 minute sleeps: 45 minutes, still not due");
    power_record_wake_end(&record, 900, false);
    ok(power_update_check_due(&record, 3600), "an hour since the last check: due");
    power_record_update_checked(&record);
    power_record_wake_end(&record, 60, false);
    ok(!power_update_check_due(&record, 3600), "a short wake after a check is not due");
    ok(power_update_check_due(&record, 60), "a configured interval of a minute is due");
    power_record_reset(&record);
    power_record_update_checked(&record);
    power_record_update_failed(&record);
    power_record_wake_end(&record, 3000, false);
    ok(!power_update_check_due(&record, 3600), "one failed check doubles the wait: 50 minutes is not an hour and a half");
    power_record_wake_end(&record, 4200, false);
    ok(power_update_check_due(&record, 3600), "and 2 hours is");
    power_record_update_failed(&record);
    power_record_update_failed(&record);
    power_record_update_failed(&record);
    power_record_update_failed(&record);
    power_record_wake_end(&record, 3600 * 7, false);
    ok(!power_update_check_due(&record, 3600), "four failures wait 8 hours, not more: 7 hours is early");
    power_record_wake_end(&record, 3600, false);
    ok(power_update_check_due(&record, 3600), "and 8 hours is due");
    power_record_update_checked(&record);
    ok(record.update_failures == 0, "a check that reached the source clears the count");
    power_record_reset(&record);
    power_record_update_failed(&record);
    power_record_wake_end(&record, 80000, false);
    ok(power_update_check_due(&record, 86400 / 2 + 1) == false, "a day is the longest wait");
    power_record_wake_end(&record, 86400, false);
    ok(power_update_check_due(&record, 86400), "and a day passes it");
    record.version = POWER_RECORD_VERSION + 1;
    power_record_seal(&record);
    ok(!power_record_valid(&record), "a record of another layout version is a first wake");
    ok(sizeof record <= 64, "the record stays small in RTC memory");
}

static void transfer_and_probation(void)
{
    power_state_t state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 0);
    power_work_done(&state);
    power_lease_take(&state, POWER_LEASE_UNCONFIRMED_IMAGE, 1000);
    ok(power_decide(&state, 1000 + 599999) == POWER_STAY, "an unconfirmed image holds the panel awake for 10 minutes");
    power_decision_t after = power_decide(&state, 1000 + 600000);
    ok(after == POWER_SLEEP && power_probation_over(true, after), "and then the panel may sleep: the image is refused and rolled back");
    ok(!power_probation_over(false, after) && !power_probation_over(true, POWER_STAY), "a confirmed image, or one still held, is not rolled back");
    state = begin(POWER_MODE_DEEP, POWER_WAKE_TIMER, 0);
    power_work_done(&state);
    power_lease_take(&state, POWER_LEASE_TRANSFER, 0);
    power_lease_take(&state, POWER_LEASE_TRANSFER, 200000);
    ok(power_decide(&state, 200000 + 299999) == POWER_STAY, "progress renews the 5 minute transfer lease");
    ok(power_decide(&state, 200000 + 300000) == POWER_SLEEP, "and without it the lease ends");
    ok(!power_transfer_stalled(1000, 1000 + 120000) && power_transfer_stalled(1000, 1000 + 120001), "two minutes without progress is a stall");
    ok(!power_transfer_stalled(UINT32_MAX - 10, 100), "the stall test survives the millisecond clock wrapping");
}

static void update_decision(void)
{
    power_record_t record;
    power_record_reset(&record);
    power_record_update_checked(&record);
    ok(POWER_BATTERY_UPDATE_MIN_PERCENT == 30, "an update needs 30 % at rest");
    ok(power_update_decide(&record, 3600, false, true, 80) == POWER_UPDATE_NONE, "an hour has not passed: no check");
    ok(power_update_decide(&record, 3600, true, true, 80) == POWER_UPDATE_CHECK, "an unconfirmed image checks at once");
    power_record_wake_end(&record, 3600, false);
    ok(power_update_decide(&record, 3600, false, true, 80) == POWER_UPDATE_CHECK, "an hour on: check");
    ok(power_update_decide(&record, 3600, false, true, 29) == POWER_UPDATE_LOW_BATTERY, "29 % at rest refuses the check");
    ok(power_update_decide(&record, 3600, false, true, 30) == POWER_UPDATE_CHECK, "30 % does not");
    ok(power_update_decide(&record, 3600, false, false, 0) == POWER_UPDATE_CHECK, "a board with no cell is never short of one");
}

int main(void)
{
    states_and_leases();
    lease_bounds();
    awake_cap();
    startup_and_hold();
    interaction_window();
    clamps();
    wake_keys();
    record();
    update_decision();
    transfer_and_probation();
    printf("test_power_state: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
