/* @req PWR-14. A charger's status pin and an external-power pin into a charge state, against pin traces worked out from the
 * BQ25616 and BQ25172 datasheets' STAT tables (low charging, high done or no input, a 1 Hz blink a fault) and the LGS4056H's
 * /CHRG (low charging, no blink); then the state on up/power and on the glass.
 *
 *     cc -Wall -Wextra -Werror -o test_power_charge test_power_charge.c ../main/power_charge.c ../main/power_report.c \
 *        ../main/power_state.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "power_charge.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static power_charge_t state_of(const power_charge_window_t *window)
{
    power_charge_facts_t facts = power_charge_facts(window, POWER_CHARGE_UNKNOWN);
    return power_charge_state(facts.charging, facts.external, facts.fault);
}

/* A window over a pin whose fact holds while `holds(milliseconds)` says so, external power fixed at `external`. */
static power_charge_t window_over(int (*holds)(unsigned milliseconds, unsigned phase), unsigned phase, int external)
{
    power_charge_window_t window = { 0 };
    for (unsigned sample = 0; sample < POWER_CHARGE_SAMPLES; sample++)
        power_charge_add(&window, holds(sample * POWER_CHARGE_SAMPLE_MS, phase), external);
    return state_of(&window);
}

static int steady_on(unsigned milliseconds, unsigned phase) { (void) milliseconds; (void) phase; return 1; }
static int steady_off(unsigned milliseconds, unsigned phase) { (void) milliseconds; (void) phase; return 0; }
static int no_pin(unsigned milliseconds, unsigned phase) { (void) milliseconds; (void) phase; return -1; }
/* STAT blinking at 1 Hz, half on: `phase` milliseconds into its period when the window starts. */
static int blinking(unsigned milliseconds, unsigned phase) { return (milliseconds + phase) % 1000 < 500; }
/* Charging ends partway through the window: one change. */
static int ends(unsigned milliseconds, unsigned phase) { return milliseconds < phase; }

static void states(void)
{
    ok(window_over(steady_on, 0, 1) == POWER_CHARGE_CHARGING, "STAT low all window, power in: charging");
    ok(window_over(steady_on, 0, -1) == POWER_CHARGE_CHARGING, "STAT low with no external pin: charging");
    ok(window_over(steady_off, 0, 1) == POWER_CHARGE_FULL, "STAT high, power in: full");
    ok(window_over(steady_off, 0, 0) == POWER_CHARGE_BATTERY, "STAT high, no power in: on battery");
    ok(window_over(steady_off, 0, -1) == POWER_CHARGE_IDLE, "STAT high and no external pin: not charging, the source unknown");
    ok(window_over(no_pin, 0, 1) == POWER_CHARGE_EXTERNAL, "an external pin alone, power in: external, charge unknown");
    ok(window_over(no_pin, 0, 0) == POWER_CHARGE_BATTERY, "an external pin alone, no power: on battery");
    ok(window_over(no_pin, 0, -1) == POWER_CHARGE_NONE, "neither pin: none");
    power_charge_window_t empty = { 0 };
    ok(state_of(&empty) == POWER_CHARGE_NONE, "no read yet: none");
}

static void faults(void)
{
    int every = 1;
    for (unsigned phase = 0; phase < 1000; phase += 25) every &= window_over(blinking, phase, 1) == POWER_CHARGE_FAULT;
    ok(every, "a 1 Hz blink is a fault at every phase of its period");
    every = 1;
    for (unsigned phase = 1; phase <= (POWER_CHARGE_SAMPLES - 1) * POWER_CHARGE_SAMPLE_MS; phase += 25) every &= window_over(ends, phase, 1) == POWER_CHARGE_FULL;
    ok(every, "charging that ends inside the window is one change: the last read's state, full, not a fault");
    power_charge_window_t window = { 0 };
    power_charge_add(&window, 1, 1);
    ok(state_of(&window) == POWER_CHARGE_CHARGING, "the first read alone gives its state");
    ok(power_charge_facts(&window, POWER_CHARGE_UNKNOWN).fault == -1, "a pin that never blinked says nothing of faults: its charger may not signal them");
    power_charge_window_t blink = { .samples = POWER_CHARGE_SAMPLES, .changes = 3, .charging = 1, .external = 1 };
    power_charge_facts_t facts = power_charge_facts(&blink, POWER_CHARGE_UNKNOWN);
    ok(facts.fault == 1 && facts.charging == 0, "a blink is a fault, and no charge");
    ok(power_charge_facts(&window, facts).fault == 0, "and a steady window after it says the fault is over");
}

static void glass(void)
{
    ok(power_charge_glass_state(POWER_CHARGE_BATTERY, 9) == 1 && power_charge_glass_state(POWER_CHARGE_CHARGING, 9) == 2 &&
       power_charge_glass_state(POWER_CHARGE_FULL, 9) == 3 && power_charge_glass_state(POWER_CHARGE_EXTERNAL, 9) == 4 &&
       power_charge_glass_state(POWER_CHARGE_FAULT, 9) == 4 && power_charge_glass_state(POWER_CHARGE_IDLE, 9) == 0,
       "g.batt.state: 1 battery, 2 charging, 3 full, 4 external or a fault, 0 when the source is unknown");
    ok(power_charge_glass_state(POWER_CHARGE_NONE, 1) == 1 && power_charge_glass_state(POWER_CHARGE_NONE, 0) == 0,
       "no pin keeps the state the cell's reader gives");
}

static void payload(void)
{
    char json[POWER_REPORT_JSON_MAX];
    power_report_t report = { .charging = -1, .external = -1, .fault = -1 };
    ok(power_report_json(&report, json, sizeof json) && !strstr(json, "batt"), "no cell and no pin: no batt");
    report.charging = 1;
    ok(power_report_json(&report, json, sizeof json) && strstr(json, ",\"batt\":{\"chg\":true}}"),
       "a status pin without a cell reading: chg and charge alone");
    report = (power_report_t) { .charging = -1, .external = 1, .fault = -1 };
    ok(power_report_json(&report, json, sizeof json) && strstr(json, ",\"batt\":{\"ext\":true}}"), "an external pin alone: ext, no chg");
    report = (power_report_t) { .has_battery = true, .battery_millivolts = 3900, .battery_percent = 71, .charging = 0, .external = 1, .fault = 1 };
    ok(power_report_json(&report, json, sizeof json)
           && strstr(json, ",\"batt\":{\"mv\":3900,\"pct\":71,\"chg\":false,\"ext\":true,\"fault\":true}}"), "with a cell reading: every key");
    report = (power_report_t) { .has_battery = true, .battery_millivolts = 3900, .battery_percent = 71, .charging = -1, .external = -1, .fault = -1 };
    ok(power_report_json(&report, json, sizeof json) && strstr(json, ",\"batt\":{\"mv\":3900,\"pct\":71}}"), "no charger known: as before");
}

static void awake(void)
{
    power_awake_t state = { 0 };
    power_report_t reading = { .charging = 0, .external = 0, .fault = -1 };
    uint32_t now = 1000;
    ok(power_awake_due(&state, &reading, POWER_BAND_OK, now), "the first pass reports");
    power_awake_sent(&state, &reading, POWER_BAND_OK, now);
    now += POWER_AWAKE_SPACING_MS;
    ok(!power_awake_due(&state, &reading, POWER_BAND_OK, now), "an unchanged state is no news");
    reading.charging = reading.external = 1;
    ok(!power_awake_due(&state, &reading, POWER_BAND_OK, now - 1), "a change waits out the spacing");
    ok(power_awake_due(&state, &reading, POWER_BAND_OK, now), "plugged in: news at once after the spacing");
    power_awake_sent(&state, &reading, POWER_BAND_OK, now);
    ok(!power_awake_due(&state, &reading, POWER_BAND_OK, now + POWER_AWAKE_PERIOD_MS), "and not again while it holds");
}

int main(void)
{
    states();
    faults();
    glass();
    payload();
    awake();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
