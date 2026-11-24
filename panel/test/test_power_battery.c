/* @req PWR-4 @req HW-132 @req PWR-10
 *
 *     cc -Wall -Wextra -Werror -o test_power_battery test_power_battery.c ../main/power_battery.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "power_battery.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* A fake ADC: a script of reads, a log of the switch and the waits, in order. */
typedef struct {
    uint32_t script[64];
    int length, next, bad_every;
    char log[64];
    int log_length, switched_on, waited_before_first_read;
    uint32_t last_wait;
} rig_t;

static void log_char(rig_t *rig, char letter)
{
    if (rig->log_length < 63) rig->log[rig->log_length++] = letter;
}

static void rig_enable(void *context, int pin, bool on)
{
    rig_t *rig = context;
    (void) pin;
    rig->switched_on = on;
    log_char(rig, on ? 'E' : 'e');
}

static void rig_wait(void *context, uint32_t milliseconds)
{
    rig_t *rig = context;
    rig->last_wait = milliseconds;
    log_char(rig, 'W');
}

static bool rig_read(void *context, int adc, uint32_t *millivolts)
{
    rig_t *rig = context;
    (void) adc;
    log_char(rig, 'r');
    int index = rig->next++;
    if (rig->bad_every && index % rig->bad_every == 0) return false;
    *millivolts = rig->script[index % rig->length];
    return true;
}

static power_battery_io_t io_of(rig_t *rig)
{
    return (power_battery_io_t) { rig, rig_enable, rig_wait, rig_read };
}

static void filled(rig_t *rig, uint32_t value)
{
    memset(rig, 0, sizeof *rig);
    rig->length = 1;
    rig->script[0] = value;
}

static void sampling(void)
{
    power_battery_pins_t pins = { 1, 200, 6, POWER_CHEMISTRY_LIPO };
    rig_t rig;
    filled(&rig, 1900);
    power_battery_io_t io = io_of(&rig);
    uint16_t millivolts = 0;
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 3800, "1.9 V at the pin through a divider of 2.0 is 3.8 V");
    ok(!strncmp(rig.log, "EW", 2) && rig.last_wait == POWER_BATTERY_SETTLE_MS, "the switch goes on, then 10 ms pass");
    ok(rig.log_length == 2 + POWER_BATTERY_SAMPLES + 1 && rig.log[rig.log_length - 1] == 'e' && !rig.switched_on,
       "then sixteen reads, then the switch goes off");

    memset(&rig, 0, sizeof rig);
    uint32_t noisy[16] = { 1900, 1900, 1900, 1900, 1900, 1900, 1900, 1900, 5, 4095, 1900, 1900, 3000, 3000, 1900, 1900 };
    memcpy(rig.script, noisy, sizeof noisy);
    rig.length = 16;
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 3800, "the median ignores a few wild reads");

    memset(&rig, 0, sizeof rig);
    rig.length = 1;
    rig.script[0] = 1900;
    rig.bad_every = 8;
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 3800, "two failed reads in sixteen still make a reading");
    rig.next = 0;
    rig.bad_every = 2;
    ok(!power_battery_sample(&pins, &io, &millivolts) && !rig.switched_on, "half the reads failing makes none, and the switch is off");

    power_battery_pins_t without_switch = { 1, 200, -1, POWER_CHEMISTRY_LIPO };
    filled(&rig, 2000);
    ok(power_battery_sample(&without_switch, &io, &millivolts) && millivolts == 4000 && rig.log[0] == 'r',
       "a board with no enable pin reads at once");
    power_battery_pins_t none = { -1, 200, 6, POWER_CHEMISTRY_LIPO }, no_divider = { 1, 0, 6, 0 }, odd_cell = { 1, 200, 6, 9 };
    filled(&rig, 2000);
    ok(!power_battery_sample(&none, &io, &millivolts) && rig.log_length == 0, "no adc pin: no battery, nothing touched");
    ok(!power_battery_declared(&no_divider) && !power_battery_declared(&odd_cell) && power_battery_declared(&pins),
       "a divider of nothing or a chemistry this build lacks is not a battery");
    filled(&rig, 40000);
    ok(!power_battery_sample(&pins, &io, &millivolts), "a reading past 16 bits is no cell, not a wrapped one");
}

/* A pin with nothing behind it is no battery: it reads near 0 V, at the rail, or drifts. */
static void no_cell(void)
{
    power_battery_pins_t pins = { 1, 200, 6, POWER_CHEMISTRY_LIPO };
    rig_t rig;
    power_battery_io_t io = io_of(&rig);
    uint16_t millivolts = 0;
    filled(&rig, 20);
    ok(!power_battery_sample(&pins, &io, &millivolts) && !rig.switched_on, "a floating pin at 20 mV (40 mV through the divider) is no cell, and the switch is off");
    filled(&rig, 3100);
    ok(!power_battery_sample(&pins, &io, &millivolts), "a pin at the 3.3 V rail (6.2 V through the divider) is no cell");
    filled(&rig, 1249);
    ok(!power_battery_sample(&pins, &io, &millivolts), "2.498 V is under a cell's range");
    filled(&rig, 1250);
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 2500, "2.500 V is a deeply discharged cell");
    filled(&rig, 2250);
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 4500, "4.500 V is a cell on a charger");
    filled(&rig, 2251);
    ok(!power_battery_sample(&pins, &io, &millivolts), "4.502 V is not");

    memset(&rig, 0, sizeof rig);
    for (int index = 0; index < 16; index++) rig.script[index] = 1000 + (uint32_t) index * 40;
    rig.length = 16;
    ok(!power_battery_sample(&pins, &io, &millivolts), "reads drifting 600 mV over a plausible median are a floating pin");
    memset(&rig, 0, sizeof rig);
    for (int index = 0; index < 16; index++) rig.script[index] = 1890 + (uint32_t) (index % 4) * 10;
    rig.length = 16;
    ok(power_battery_sample(&pins, &io, &millivolts) && millivolts == 3800 + 20, "a cell's reads 30 mV wide are one reading");
    ok(power_battery_is_cell(3000) && !power_battery_is_cell(0) && !power_battery_is_cell(7400), "a pack of two is no one cell's voltage");
}

static void percent_and_floor(void)
{
    ok(power_battery_percent(0, 4200) == 100 && power_battery_percent(0, 4300) == 100, "full is 100 and stays there");
    ok(power_battery_percent(0, 3300) == 0 && power_battery_percent(0, 3000) == 0, "the empty end is 0");
    ok(power_battery_percent(0, 3790) == 30 && power_battery_percent(0, 3980) == 70, "a table point reads as itself");
    ok(power_battery_percent(0, 3750) > 15 && power_battery_percent(0, 3750) < 30, "between points it interpolates");
    uint8_t before = 0;
    int monotonic = 1;
    for (uint16_t millivolts = 3000; millivolts <= 4300; millivolts += 5) {
        uint8_t now = power_battery_percent(0, millivolts);
        if (now < before) monotonic = 0;
        before = now;
    }
    ok(monotonic, "the percent never falls as the voltage rises");
    ok(power_battery_percent(5, 4000) == 0, "an unknown chemistry reads 0");
    ok(power_battery_below_floor(3399) && !power_battery_below_floor(3400), "the floor is 3.40 V, below it and not at it");
    ok(!power_battery_allows_update(29) && power_battery_allows_update(30), "an update needs 30 %");
    ok(power_battery_hold_seconds(false, 0, 1800, false) == 1800, "a panel with no battery is held as asked");
    ok(power_battery_hold_seconds(true, 29, 300, true) == 0, "a cell under 30 % is not held, forced or not");
    ok(power_battery_hold_seconds(true, 29, 0, false) == 0, "...but a HOLD 0 lets go");
    ok(power_battery_hold_seconds(true, 80, 1500, false) == 600, "a held wake on a battery is capped at 10 minutes");
    ok(power_battery_hold_seconds(true, 80, 1500, true) == 1500, "...unless forced");
    ok(power_battery_hold_seconds(true, 30, 300, false) == 300, "30 % holds a short lease");
}

int main(void)
{
    sampling();
    no_cell();
    percent_and_floor();
    printf("test_power_battery: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
