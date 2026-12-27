/* @req PWR-7 @req PWR-2 @req UI-13
 * The startup lease ends with the wake's work, a wake that never settles still ends, and a woken panel draws nothing
 * before its screen is in. Pure rules; the glue is power_sleep.c and panel_keys.c.
 *
 *     cc -Wall -Wextra -Werror -o test_power_gate test_power_gate.c ../main/power_state.c -I../main
 */
#include <stdio.h>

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

static void startup_lease(void)
{
    power_state_t state;
    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_FIRST, 0, 1000);
    ok((state.leases & POWER_LEASE_STARTUP) && power_decide(&state, 1000) == POWER_STAY, "a first wake holds the startup lease");
    power_work_done(&state);
    ok(!(state.leases & POWER_LEASE_STARTUP) && power_decide(&state, 1000) == POWER_SLEEP, "the work done ends it: the wake sleeps at once");

    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_FIRST, 0, 1000);
    power_lease_take(&state, POWER_LEASE_TRANSFER, 1000);
    power_work_done(&state);
    ok(power_decide(&state, 1000 + 250000) == POWER_STAY, "a moving transfer still holds a first wake past its work");

    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_FIRST, 0, 1000);
    ok(power_decide(&state, 1000 + 44999) == POWER_STAY && (state.leases & POWER_LEASE_STARTUP), "the lease holds for 45 s");
    ok(power_decide(&state, 1000 + 45000) == POWER_STAY && !state.leases, "its bound ends it, and the awake budget still binds");

    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_KEY, 0, 1000);
    power_work_done(&state);
    ok(power_decide(&state, 1000 + 1) == POWER_STAY, "work done does not end a key wake's interaction lease");
    power_wake_begin(&state, POWER_MODE_DEEP, POWER_WAKE_FIRST, 0, 1000);
    power_hold_request(&state, 600, 1000);
    power_work_done(&state);
    ok(power_decide(&state, 1000 + 599999) == POWER_STAY && power_decide(&state, 1000 + 600000) == POWER_SLEEP,
       "a hold outlives the work, then ends at its length");
}

static void kept_glass(void)
{
    ok(!power_wake_keeps_glass(POWER_WAKE_FIRST, false), "a cold start draws whatever it has");
    ok(power_wake_keeps_glass(POWER_WAKE_TIMER, false), "a timer wake with no screen loaded keeps the image");
    ok(power_wake_keeps_glass(POWER_WAKE_KEY, false), "a button wake with no screen loaded keeps the image, past the gate's deadline too");
    ok(!power_wake_keeps_glass(POWER_WAKE_TIMER, true) && !power_wake_keeps_glass(POWER_WAKE_KEY, true), "a loaded screen is drawn");
}

static void wake_that_never_settles(void)
{
    uint32_t start = 0xFFFFFF00u;
    for (int wake = POWER_WAKE_FIRST; wake <= POWER_WAKE_KEY; wake++) {
        power_state_t state;
        power_wake_begin(&state, POWER_MODE_DEEP, (power_wake_t) wake, 0, start);
        power_lease_release(&state, POWER_LEASE_INTERACTION);
        power_lease_release(&state, POWER_LEASE_STARTUP);
        ok(power_decide(&state, start + 89999) == POWER_STAY, "an unfinished wake stays under the awake budget");
        ok(power_decide(&state, start + 90000) == POWER_SLEEP_FORCED, "and is forced to sleep at 90 s, with no flush ever counted");
    }
}

static power_gate_t gate_of(bool sleeper, power_wake_t wake, bool credentials)
{
    power_gate_t gate;
    power_gate_begin(&gate, sleeper, wake, credentials, 1000);
    return gate;
}

static void timer_wake_gate(void)
{
    power_gate_t gate = gate_of(true, POWER_WAKE_TIMER, true);
    ok(gate.closed, "a timer wake starts gathering");
    ok(!power_gate_step(&gate, false, 1000 + 20000) && !power_gate_step(&gate, false, 1000 + 600000) && gate.closed,
       "a timer wake has no deadline: a placeholder over the kept picture is worse than none");
    ok(power_gate_step(&gate, true, 1000 + 4000) && !gate.closed, "the retained screen opens it");
    ok(!power_gate_step(&gate, true, 1000 + 5000), "and only once");
    gate = gate_of(true, POWER_WAKE_TIMER, false);
    ok(gate.closed, "a timer wake gathers whatever its credentials say");
    gate = gate_of(false, POWER_WAKE_TIMER, true);
    ok(!gate.closed, "a panel that does not sleep gathers nothing");
}

static void person_and_first_wake_gate(void)
{
    power_wake_t kinds[] = { POWER_WAKE_KEY, POWER_WAKE_FIRST };
    for (int index = 0; index < 2; index++) {
        power_gate_t gate = gate_of(true, kinds[index], true);
        ok(gate.closed, "a key or first wake with credentials starts gathering");
        ok(!power_gate_step(&gate, false, 1000 + 19999), "and waits for the screen up to 20 s");
        ok(power_gate_step(&gate, false, 1000 + 20000) && !gate.closed, "then draws what it has");
        gate = gate_of(true, kinds[index], true);
        ok(power_gate_step(&gate, true, 1000 + 3000), "the retained screen opens it earlier");
        gate = gate_of(true, kinds[index], false);
        ok(!gate.closed, "without credentials nothing is coming: the setup screen is drawn at once");
        gate = gate_of(false, kinds[index], true);
        ok(!gate.closed, "a panel that does not sleep gathers nothing");
    }
    power_gate_t wrapped;
    power_gate_begin(&wrapped, true, POWER_WAKE_KEY, true, 0xFFFFFF00u);
    ok(!power_gate_step(&wrapped, false, 0xFFFFFF00u + 19999) && power_gate_step(&wrapped, false, 0xFFFFFF00u + 20000),
       "the deadline holds across the clock wrapping");
}

static void keys_and_the_gate(void)
{
    power_gate_t gate = gate_of(true, POWER_WAKE_KEY, true);
    ok(!power_gate_press(&gate, true) && gate.closed, "the key that woke the panel does not open the gate (UI-13)");
    ok(power_gate_press(&gate, false) && !gate.closed, "the next key does, so its answer is drawn");
    ok(!power_gate_press(&gate, false), "and only once");
    gate = gate_of(true, POWER_WAKE_TIMER, true);
    ok(power_gate_press(&gate, false), "a key during a timer wake opens it");
}

int main(void)
{
    startup_lease();
    kept_glass();
    wake_that_never_settles();
    timer_wake_gate();
    person_and_first_wake_gate();
    keys_and_the_gate();
    printf("test_power_gate: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
