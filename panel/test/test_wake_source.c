/* The wake-source core over fake hardware: registry rules, arm and disarm per sleep mode, policy, cause, action. The core
 * and this test link no NVS and no IDF. @req PWR-9
 *
 *     python3 wake_vectors_tables.py wake_vectors.json wake_vectors.inc
 *     cc -Wall -Wextra -Werror -o test_wake_source test_wake_source.c ../main/wake_source.c fake_wake_hardware.c \
 *        ../main/power_battery.c -I../main && ./test_wake_source
 */
#include <stdio.h>
#include <string.h>

#include "fake_wake_hardware.h"
#include "power_battery.h"
#include "wake_source.h"
#include "wake_vectors.inc"

enum { S3_LIKE, C3_LIKE, TIMER_ONLY };   /* the order of wake_vectors.json's targets */

#define MODE(name) (1u << SLEEP_MODE_##name)
#define KEY(name, pin, modes) { name, WAKE_CLASS_GPIO, modes, pin, WAKE_LEVEL_LOW, WAKE_PULL_UP, WAKE_ACTION_CONSUME_PRESS }

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static wake_registry_t make(int target, const wake_source_config_t *sources, int count)
{
    wake_registry_t registry;
    fake_wake_reset();
    wake_registry_start(&registry, &VECTOR_TARGETS[target], fake_wake_operations);
    for (int index = 0; index < count; index++)
        if (wake_registry_add(&registry, &sources[index]) != WAKE_STATUS_OK) printf("  FAIL  setup: source %d refused\n", index), fails++;
    return registry;
}

static const wake_policy_t FREE = { .network_allowed = true, .timer_seconds = 900 };

static const wake_source_config_t THREE_KEYS[] = {
    KEY("prev", 2, MODE(DISPLAY_OFF) | MODE(DEEP)), KEY("next", 3, MODE(DISPLAY_OFF) | MODE(DEEP)), KEY("act", 5, MODE(DISPLAY_OFF) | MODE(DEEP)),
};
/* A panel that can sleep light: a key, the touch interrupt, the console and the radio. */
static const wake_source_config_t LIGHT_SLEEPER[] = {
    KEY("boot", 0, MODE(DISPLAY_OFF) | MODE(LIGHT)),
    { "touch", WAKE_CLASS_TOUCH, MODE(DISPLAY_OFF) | MODE(LIGHT), 4, WAKE_LEVEL_LOW, WAKE_PULL_NONE, WAKE_ACTION_CONSUME_PRESS },
    { "usb", WAKE_CLASS_SERIAL, MODE(LIGHT), -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_HOLD_AWAKE },
    { "link", WAKE_CLASS_NETWORK, MODE(LIGHT), -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_SERVICE_LINK },
};

static void vectors(void)
{
    for (size_t vector_index = 0; vector_index < sizeof VECTORS / sizeof VECTORS[0]; vector_index++) {
        const wake_vector_t *vector = &VECTORS[vector_index];
        wake_registry_t registry;
        wake_registry_start(&registry, &VECTOR_TARGETS[vector->target], fake_wake_operations);
        for (int index = 0; index < vector->count; index++) {
            wake_status_t got = wake_registry_add(&registry, &vector->sources[index]);
            checks++;
            if (got != vector->expect[index]) {
                fails++;
                printf("  FAIL  %s: source %s is %s, wanted %s\n", vector->name, vector->sources[index].name, wake_status_name(got),
                       wake_status_name(vector->expect[index]));
            }
        }
    }
}

static void arm_and_disarm_per_mode(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &FREE);
    ok(report.armed_mask == 7 && !report.refused_mask && report.timer_armed && report.timer_seconds == 900 && report.may_sleep,
       "deep: the three keys and the timer arm");
    ok(fake_wake_call_count() == 4 && fake_wake_call(1)->pin == 2 && fake_wake_call(3)->pin == 5 && fake_wake_commit_count() == 1 &&
       fake_wake_call(0)->wake_class == WAKE_CLASS_TIMER && fake_wake_call(0)->seconds == 900 && fake_wake_call(0)->mode == SLEEP_MODE_DEEP,
       "the timer arms first, then the keys in board order, then the pads commit once");
}

static void disarm_undoes_arm(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &FREE);
    wake_disarm_all(&registry);
    ok(fake_wake_call_count() == 8 && !fake_wake_call(4)->armed && fake_wake_call(4)->pin == 2 && !fake_wake_call(7)->armed &&
       fake_wake_call(7)->wake_class == WAKE_CLASS_TIMER && fake_wake_call(7)->mode == SLEEP_MODE_DEEP, "disarm undoes each, in the mode it was armed for");
    wake_disarm_all(&registry);
    ok(fake_wake_call_count() == 8, "disarming twice does nothing");
}

static void arming_moves_between_modes(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_DISPLAY_OFF, &FREE);
    ok(report.armed_mask == 7 && !report.timer_armed && report.may_sleep, "display off: the keys, no timer (the CPU runs)");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &FREE);
    ok(report.armed_mask == 7 && report.timer_armed && fake_wake_call(3)->armed == false && fake_wake_call(3)->mode == SLEEP_MODE_DISPLAY_OFF,
       "arming the next mode first disarms the last, in the mode that was left");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &FREE);
    ok(!report.armed_mask && !report.refused_mask && report.timer_armed && report.timer_seconds == 900,
       "a mode a source does not list neither arms nor refuses it");
}

static void odd_modes_arm_nothing(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_COUNT, &FREE);
    ok(!report.may_sleep && !report.armed_mask && !report.timer_armed, "an unknown mode arms nothing and is not entered");
    wake_disarm_all(&registry);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_ACTIVE, &FREE);
    ok(!report.armed_mask && !report.timer_armed && report.may_sleep, "active arms nothing");
}

static void refusals_are_reported(void)
{
    wake_registry_t registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &FREE);
    ok(report.armed_mask == 0xF && !report.refused_mask, "light: key, touch, console and radio arm");

    wake_policy_t policy = FREE;
    policy.network_allowed = false;
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &policy);
    ok(report.armed_mask == 7 && report.refused_mask == 8 && report.refused_reason[3] == WAKE_REFUSED_NETWORK_OFF, "the radio is refused when the network is not allowed");

    policy = FREE;
    policy.disabled_mask = 0x2;
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &policy);
    ok(report.armed_mask == 0xD && report.refused_mask == 2 && report.refused_reason[1] == WAKE_REFUSED_DISABLED, "the user's switch-off refuses one source by index");

    fake_wake_fail_arm(WAKE_CLASS_SERIAL, true);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &FREE);
    ok(report.armed_mask == 0xB && report.refused_mask == 4 && report.refused_reason[2] == WAKE_REFUSED_HARDWARE, "a pad the hardware refuses is reported, not dropped");
    fake_wake_fail_arm(WAKE_CLASS_SERIAL, false);
    ok(!strcmp(wake_refusal_name(WAKE_REFUSED_NETWORK_OFF), "network_off") && !strcmp(wake_status_name(WAKE_STATUS_PAD_NOT_DEEP), "pad_not_deep"),
       "refusals have names");

    static const wake_source_config_t voice = { "word", WAKE_CLASS_VOICE, MODE(DISPLAY_OFF), -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_DISPLAY_ON };
    registry = make(S3_LIKE, &voice, 1);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DISPLAY_OFF, &FREE);
    ok(!report.armed_mask && report.refused_reason[0] == WAKE_REFUSED_VOICE_OFF, "voice stays off until its owner turns it on");
    policy = FREE;
    policy.voice_enabled = true;
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DISPLAY_OFF, &policy);
    ok(report.armed_mask == 1, "voice arms when enabled");
}

static void the_timer_is_the_fallback(void)
{
    wake_registry_t registry = make(S3_LIKE, NULL, 0);
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &(wake_policy_t) { 0 });
    ok(report.timer_armed && report.timer_seconds == WAKE_TIMER_CAP_SECONDS && report.may_sleep, "deep with no source and no wanted interval: the timer at the cap");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &(wake_policy_t) { .timer_seconds = 600 });
    ok(report.timer_seconds == 600, "a wanted interval is armed as it is");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &(wake_policy_t) { .timer_seconds = WAKE_TIMER_CAP_SECONDS + 1 });
    ok(report.timer_seconds == WAKE_TIMER_CAP_SECONDS, "an interval past the cap is cut to it");

    registry = make(S3_LIKE, THREE_KEYS, 3);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &(wake_policy_t) { 0 });
    ok(report.armed_mask == 7 && !report.timer_armed && report.may_sleep, "keys armed and no interval wanted: a key-only sleep");

    registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &(wake_policy_t) { .battery_floor = true, .disabled_mask = 0xF });
    ok(!report.armed_mask && report.timer_armed && report.timer_seconds == WAKE_TIMER_CAP_SECONDS && report.may_sleep,
       "every source refused: the timer at the cap is what is left");

    static const wake_source_config_t pad = KEY("act", 5, MODE(DEEP));
    registry = make(S3_LIKE, &pad, 1);
    fake_wake_fail_arm(WAKE_CLASS_GPIO, true);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &(wake_policy_t) { 0 });
    ok(!report.armed_mask && report.refused_reason[0] == WAKE_REFUSED_HARDWARE && report.timer_armed && report.timer_seconds == WAKE_TIMER_CAP_SECONDS && !fake_wake_commit_count(),
       "the only source fails and no interval was wanted: the timer at the cap, and no pad is committed");
    fake_wake_fail_arm(WAKE_CLASS_GPIO, false);

    registry = make(TIMER_ONLY, NULL, 0);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &FREE);
    ok(!report.timer_armed && !report.may_sleep, "nothing can wake this mode: it is not entered");
    fake_wake_fail_arm(WAKE_CLASS_TIMER, true);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &FREE);
    ok(!report.timer_armed && !report.may_sleep, "a timer that fails to arm leaves nothing: not entered");
    fake_wake_fail_arm(WAKE_CLASS_TIMER, false);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_POWER_OFF_ALARM, &FREE);
    ok(!report.may_sleep, "power off with an alarm needs an alarm source");
}

static void battery_floor_policy(void)
{
    wake_registry_t registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    wake_policy_t floor = FREE;
    floor.battery_floor = true;
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &floor);
    ok(report.armed_mask == 1 && report.refused_mask == 0xE && report.refused_reason[1] == WAKE_REFUSED_BATTERY_FLOOR &&
       report.refused_reason[2] == WAKE_REFUSED_BATTERY_FLOOR && report.refused_reason[3] == WAKE_REFUSED_BATTERY_FLOOR,
       "below the floor only the key arms in light sleep");
    ok(report.timer_armed && report.timer_seconds == WAKE_TIMER_CAP_SECONDS, "and the timer is the long one, whatever interval was wanted");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DISPLAY_OFF, &floor);
    ok(report.armed_mask == 1 && report.refused_mask == 2 && !report.timer_armed, "display off obeys the floor too");

    registry = make(S3_LIKE, THREE_KEYS, 3);
    report = wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &floor);
    ok(report.armed_mask == 7 && report.timer_seconds == WAKE_TIMER_CAP_SECONDS, "deep: the keys and the long timer");

    static const wake_source_config_t power_key = { "power", WAKE_CLASS_PMIC, MODE(LIGHT), 6, WAKE_LEVEL_LOW, WAKE_PULL_UP, WAKE_ACTION_POWER_OFF };
    static const wake_target_t power_chip_target = { .class_mode_mask = { [WAKE_CLASS_PMIC] = MODE(LIGHT), [WAKE_CLASS_TIMER] = MODE(LIGHT) },
                                               .light_gpio_mask = ~0ull };
    wake_registry_start(&registry, &power_chip_target, fake_wake_operations);
    ok(wake_registry_add(&registry, &power_key) == WAKE_STATUS_OK, "a PMIC power key joins");
    report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &floor);
    ok(report.armed_mask == 1, "a power key counts as a key under the floor");
}

/* A light sleeper never reboots: the cell is read at every wake and the policy and the HOLD follow that reading. */
static void hold_and_floor_follow_the_cell(void)
{
    wake_registry_t registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    const uint16_t readings[] = { 3900, 3700, 3380 };   /* millivolts at three wakes */
    const uint32_t hold_granted[] = { 300, 0, 0 };   /* 3700 mV is 15 %: above the floor, below the HOLD minimum */
    uint8_t stale_percent = power_battery_percent(POWER_CHEMISTRY_LIPO, readings[0]);
    for (int wake = 0; wake < 3; wake++) {
        uint8_t percent = power_battery_percent(POWER_CHEMISTRY_LIPO, readings[wake]);
        wake_policy_t policy = FREE;
        policy.battery_floor = power_battery_below_floor(readings[wake]);
        wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &policy);
        ok(report.armed_mask == (policy.battery_floor ? 1u : 0xFu), "the arm set follows this wake's reading");
        ok(power_battery_hold_seconds(true, percent, 300, false) == hold_granted[wake], "a HOLD is judged on this wake's percent");
    }
    ok(power_battery_hold_seconds(true, stale_percent, 300, false) == 300, "the first wake's percent would still grant it: it must be read again");
    wake_policy_t recovered = FREE;
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &recovered);
    ok(report.armed_mask == 0xF && !report.refused_mask, "a charged cell arms everything again: no refusal is kept");
}

static wake_hardware_cause_t cause_of(uint32_t causes, uint64_t pin_mask)
{
    return (wake_hardware_cause_t) { causes, pin_mask, 0 };
}

static void a_pad_names_its_source(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_event_t event;
    wake_hardware_cause_t cause = cause_of(WAKE_CAUSE_GPIO, 1ull << 5);
    ok(wake_cause_resolve(&registry, &cause, SLEEP_MODE_DEEP, &event) && event.source_index == 2 && event.pin == 5 && event.wake_class == WAKE_CLASS_GPIO &&
       !event.also_fired_mask && !strcmp(wake_source_name(&registry, event.source_index), "act"), "a pad in the status resolves to its source");
    cause = cause_of(WAKE_CAUSE_GPIO, (1ull << 3) | (1ull << 5));
    ok(wake_cause_resolve(&registry, &cause, SLEEP_MODE_DEEP, &event) && event.source_index == 1 && event.also_fired_mask == 4,
       "two pads at once: the first in board order, the other listed");
    cause = cause_of(WAKE_CAUSE_GPIO | WAKE_CAUSE_TIMER, 1ull << 2);
    ok(wake_cause_resolve(&registry, &cause, SLEEP_MODE_DEEP, &event) && event.source_index == 0, "a key and the timer together: the key");
}

static void software_and_timer_causes(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    wake_event_t event;
    wake_hardware_cause_t cause = cause_of(WAKE_CAUSE_TIMER, 0);
    ok(wake_cause_resolve(&registry, &cause, SLEEP_MODE_DEEP, &event) && event.source_index == WAKE_SOURCE_TIMER &&
       !strcmp(wake_source_name(&registry, event.source_index), "timer"), "the timer alone names the timer");
    cause = cause_of(WAKE_CAUSE_GPIO, 1ull << 9);
    ok(!wake_cause_resolve(&registry, &cause, SLEEP_MODE_DEEP, &event) && event.source_index == WAKE_SOURCE_NONE &&
       event.action == WAKE_ACTION_IGNORE && !strcmp(wake_source_name(&registry, event.source_index), "none"), "a pad nobody declared names nobody");
    cause = cause_of(WAKE_CAUSE_GPIO, 1ull << 2);
    ok(!wake_cause_resolve(&registry, &cause, SLEEP_MODE_LIGHT, &event), "a source that does not list the mode slept in cannot have woken it");
    cause = cause_of(WAKE_CAUSE_SOFTWARE, 0);
    ok(wake_cause_resolve(&registry, &cause, SLEEP_MODE_DISPLAY_OFF, &event) && event.source_index == WAKE_SOURCE_CONTROL && event.wake_class == WAKE_CLASS_CONTROL,
       "a control line names the control channel");
}

static wake_action_t action_after(wake_registry_t *registry, uint32_t causes, uint64_t pins, sleep_mode_t sleeping_mode)
{
    wake_event_t event;
    wake_hardware_cause_t cause = cause_of(causes, pins);
    wake_cause_resolve(registry, &cause, sleeping_mode, &event);
    return wake_action_for(&event, sleeping_mode);
}

static void what_a_wake_does(void)
{
    wake_registry_t registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 0, SLEEP_MODE_DISPLAY_OFF) == WAKE_ACTION_CONSUME_PRESS, "a key from display off is consumed");
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_CONSUME_PRESS, "a key from light sleep is consumed");
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 4, SLEEP_MODE_LIGHT) == WAKE_ACTION_CONSUME_PRESS, "a touch interrupt is consumed");
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 0, SLEEP_MODE_ACTIVE) == WAKE_ACTION_IGNORE, "an awake panel has nothing to wake");
    ok(action_after(&registry, WAKE_CAUSE_TIMER, 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_CHECK_IN, "a timer wake is a check-in");
    ok(action_after(&registry, WAKE_CAUSE_WIFI, 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_SERVICE_LINK, "a network wake serves the link");
    ok(action_after(&registry, WAKE_CAUSE_UART, 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_HOLD_AWAKE, "a console wake keeps the panel awake");
    ok(action_after(&registry, WAKE_CAUSE_SOFTWARE, 0, SLEEP_MODE_DISPLAY_OFF) == WAKE_ACTION_DISPLAY_ON, "the WAKE verb lights a display that is off");
    ok(action_after(&registry, WAKE_CAUSE_SOFTWARE, 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_IGNORE, "the WAKE verb does not wake a sleeper");
    ok(action_after(&registry, WAKE_CAUSE_SOFTWARE, 0, SLEEP_MODE_ACTIVE) == WAKE_ACTION_IGNORE, "the WAKE verb leaves an active panel alone");
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 9, SLEEP_MODE_LIGHT) == WAKE_ACTION_IGNORE, "an unnamed cause does nothing");

    static const wake_source_config_t word = { "word", WAKE_CLASS_VOICE, MODE(ACTIVE) | MODE(DISPLAY_OFF), -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_DISPLAY_ON };
    registry = make(S3_LIKE, &word, 1);
    ok(action_after(&registry, WAKE_CAUSE_SOFTWARE, 0, SLEEP_MODE_DISPLAY_OFF) == WAKE_ACTION_DISPLAY_ON, "a spoken word lights a display that is off");
    ok(action_after(&registry, WAKE_CAUSE_SOFTWARE, 0, SLEEP_MODE_ACTIVE) == WAKE_ACTION_IGNORE, "and does nothing to a panel that is on");

    static const wake_source_config_t boot_lights = { "boot", WAKE_CLASS_GPIO, MODE(DISPLAY_OFF), 0, WAKE_LEVEL_LOW, WAKE_PULL_UP, WAKE_ACTION_DISPLAY_ON };
    registry = make(S3_LIKE, &boot_lights, 1);
    ok(action_after(&registry, WAKE_CAUSE_GPIO, 1u << 0, SLEEP_MODE_DISPLAY_OFF) == WAKE_ACTION_DISPLAY_ON, "a board may narrow its key to light the display");
}

/* A light sleeper keeps its session by waking for the broker's keepalive; that wake is a link service, not a check-in. */
static void keepalive_keeps_the_link(void)
{
    wake_registry_t registry = make(S3_LIKE, LIGHT_SLEEPER, 4);
    ok(action_after(&registry, WAKE_CAUSE_WIFI | WAKE_CAUSE_TIMER, 0, SLEEP_MODE_LIGHT) == WAKE_ACTION_SERVICE_LINK,
       "a keepalive wake that also carries the timer bit serves the link and draws nothing");
    wake_policy_t floor = FREE;
    floor.battery_floor = true;
    wake_arm_report_t report = wake_arm_for_mode(&registry, SLEEP_MODE_LIGHT, &floor);
    ok(report.refused_reason[3] == WAKE_REFUSED_BATTERY_FLOOR && report.timer_seconds == WAKE_TIMER_CAP_SECONDS,
       "below the floor the link is let go and the long timer remains");
}

/* @req PWR-3: wake_off names sources; the report's wake_allowed is what arming would take, with no hardware call. */
static void names_switch_sources_off(void)
{
    wake_registry_t registry = make(S3_LIKE, THREE_KEYS, 3);
    ok(wake_names_mask(&registry, "act,prev") == 5 && wake_names_mask(&registry, "") == 0 && wake_names_mask(&registry, NULL) == 0,
       "wake_off names become registry bits");
    ok(wake_names_mask(&registry, "ac,acts,nope,next") == 2, "a name not registered, or a part of one, switches nothing off");
    wake_policy_t policy = FREE;
    policy.disabled_mask = wake_names_mask(&registry, "next");
    fake_wake_reset();
    ok(wake_allowed_mask(&registry, SLEEP_MODE_DEEP, &policy) == 5 && fake_wake_call_count() == 0, "allowed asks no hardware");
    ok(wake_arm_for_mode(&registry, SLEEP_MODE_DEEP, &policy).armed_mask == 5, "and is what arming arms");
    ok(wake_allowed_mask(&registry, SLEEP_MODE_LIGHT, &FREE) == 0 && wake_allowed_mask(&registry, SLEEP_MODE_COUNT, &FREE) == 0,
       "a mode no source lists, or none at all, allows nothing");
}

int main(void)
{
    ok(sizeof VECTOR_TARGETS / sizeof VECTOR_TARGETS[0] == 3 && VECTOR_TARGETS[S3_LIKE].level_per_pin == false &&
       VECTOR_TARGETS[C3_LIKE].level_per_pin && VECTOR_TARGETS[TIMER_ONLY].deep_gpio_mask == 0, "the targets are in the order this test names them");
    vectors();
    arm_and_disarm_per_mode();
    disarm_undoes_arm();
    arming_moves_between_modes();
    odd_modes_arm_nothing();
    refusals_are_reported();
    the_timer_is_the_fallback();
    battery_floor_policy();
    hold_and_floor_follow_the_cell();
    a_pad_names_its_source();
    software_and_timer_causes();
    what_a_wake_does();
    keepalive_keeps_the_link();
    names_switch_sources_off();
    printf("test_wake_source: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
