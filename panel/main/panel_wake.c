/* @req PWR-9 */
#include "panel_wake.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <stdio.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "board_wake.h"
#include "target_wake.h"
#include "wake_line.h"
#include "wake_source.h"

static const char *TAG = "wake";

#define SAME(a, b) ((int) (a) == (int) (b))
_Static_assert(SAME(BOARD_WAKE_CAUSE_TIMER, WAKE_CAUSE_TIMER) && SAME(BOARD_WAKE_CAUSE_PAD, WAKE_CAUSE_GPIO), "board_wake.h and wake_source.h number the causes alike");
_Static_assert(SAME(BOARD_WAKE_LEVEL_LOW, WAKE_LEVEL_LOW) && SAME(BOARD_WAKE_LEVEL_HIGH, WAKE_LEVEL_HIGH) && SAME(BOARD_WAKE_LEVEL_EDGE, WAKE_LEVEL_EDGE) &&
               SAME(BOARD_WAKE_PULL_NONE, WAKE_PULL_NONE) && SAME(BOARD_WAKE_PULL_UP, WAKE_PULL_UP) && SAME(BOARD_WAKE_PULL_DOWN, WAKE_PULL_DOWN) &&
               SAME(BOARD_WAKE_PULL_EXTERNAL, WAKE_PULL_EXTERNAL), "board_wake.h and wake_source.h number levels and pulls alike");

static bool timer_arm(const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    (void) source; (void) mode;
    return board_wake_timer_arm(seconds);
}

static void timer_disarm(const wake_source_config_t *source, sleep_mode_t mode)
{
    (void) source; (void) mode;
    board_wake_timer_disarm();
}

static bool timer_owns(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    (void) source;
    return (cause->causes & WAKE_CAUSE_TIMER) != 0;
}

static bool pad_arm(const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    (void) mode; (void) seconds;
    return board_wake_pad_arm(source->pin, source->level, source->pull);
}

static void pad_disarm(const wake_source_config_t *source, sleep_mode_t mode)
{
    (void) mode;
    board_wake_pad_disarm(source->pin);
}

static bool pad_owns(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    return (cause->causes & WAKE_CAUSE_GPIO) && (cause->pin_mask >> source->pin & 1u);
}

static void pad_commit(sleep_mode_t mode)
{
    (void) mode;
    board_wake_pads_commit();
}

static bool unbuilt_arm(const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    (void) source; (void) mode; (void) seconds;
    return false;
}

/* A class this image has no hardware for refuses to arm, so a source of it is reported and never silently "armed". */
#define UNBUILT { unbuilt_arm, NULL, NULL, NULL }
/* @req DEV-71: a presence sensor is a pad at its active level, in an image that reads one. */
#if CONFIG_PANEL_SENSOR_PRESENCE
#define PRESENCE_OPERATIONS { pad_arm, pad_disarm, pad_owns, pad_commit }
#else
#define PRESENCE_OPERATIONS UNBUILT
#endif
static const wake_class_operations_t OPERATIONS[WAKE_CLASS_COUNT] = {
    [WAKE_CLASS_TIMER] = { timer_arm, timer_disarm, timer_owns, NULL },
    [WAKE_CLASS_GPIO] = { pad_arm, pad_disarm, pad_owns, pad_commit },
    [WAKE_CLASS_TOUCH] = UNBUILT, [WAKE_CLASS_CONTROL] = { NULL, NULL, NULL, NULL }, [WAKE_CLASS_SERIAL] = UNBUILT,
    [WAKE_CLASS_NETWORK] = UNBUILT, [WAKE_CLASS_EXPANDER] = UNBUILT, [WAKE_CLASS_PMIC] = UNBUILT, [WAKE_CLASS_RTC_ALARM] = UNBUILT,
    [WAKE_CLASS_MOTION] = UNBUILT, [WAKE_CLASS_PRESENCE] = PRESENCE_OPERATIONS, [WAKE_CLASS_VOICE] = UNBUILT, [WAKE_CLASS_ULP] = UNBUILT,
    [WAKE_CLASS_TOUCH_PAD] = UNBUILT,
};

static wake_registry_t s_registry;
static char s_names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];   /* the registry keeps pointers to the ids of the line */

static void add_source(const wake_source_config_t *source)
{
    wake_status_t status = wake_registry_add(&s_registry, source);
    if (status != WAKE_STATUS_OK) ESP_LOGW(TAG, "%s (GPIO %d) is not a wake source: %s", source->name, source->pin, wake_status_name(status));
}

/* Without a wake= line the keys are the sources, as they always were: low, pulled up, deep sleep, in pad order. */
static void add_keys(const int keys[POWER_KEY_SLOTS])
{
    static const char *const names[POWER_KEY_SLOTS] = { "k0", "k1", "k2", "k3", "k4", "k5" };
    for (int pin = 0; pin <= WAKE_PIN_MAX; pin++)
        for (int slot = 0; slot < POWER_KEY_SLOTS; slot++)
            if (keys[slot] == pin)
                add_source(&(wake_source_config_t) { names[slot], WAKE_CLASS_GPIO, 1u << SLEEP_MODE_DEEP, (int16_t) pin, WAKE_LEVEL_LOW, WAKE_PULL_UP,
                                                     WAKE_ACTION_CONSUME_PRESS });
}

void panel_wake_start(const int keys[POWER_KEY_SLOTS], const char *wake)
{
    wake_source_config_t sources[WAKE_SOURCE_MAX];
    wake_disarm_all(&s_registry);
    wake_registry_start(&s_registry, &TARGET_WAKE, OPERATIONS);
    if (!board_wake_pads_supported()) return;   /* a chip with no pad wake: the timer only, whatever the line says */
    int count = wake_line_parse(wake, s_names, sources);
    if (count > 0) {
        for (int index = 0; index < count; index++) add_source(&sources[index]);
    } else {
        add_keys(keys);
    }
#ifdef BOARD_WAKE_PAD_SELFTEST
    board_wake_selftest(TARGET_WAKE.deep_gpio_mask);
#endif
}

uint32_t panel_wake_key_mask(void)
{
    uint32_t mask = 0;
    for (int index = 0; index < s_registry.count; index++) {
        const wake_source_config_t *source = &s_registry.sources[index];
        if ((source->mode_mask & (1u << SLEEP_MODE_DEEP)) && source->pin >= 0 && source->pin < 32) mask |= 1u << source->pin;
    }
    return mask;
}

static wake_policy_t deep_policy(uint32_t seconds, bool below_floor, const char *wake_off)
{
    return (wake_policy_t) { .battery_floor = below_floor, .network_allowed = true, .timer_seconds = seconds,
                             .disabled_mask = wake_names_mask(&s_registry, wake_off) };
}

bool panel_wake_arm_deep(uint32_t seconds, bool below_floor, const char *wake_off)
{
    wake_policy_t policy = deep_policy(seconds, below_floor, wake_off);
    wake_arm_report_t report = wake_arm_for_mode(&s_registry, SLEEP_MODE_DEEP, &policy);
    for (int index = 0; index < s_registry.count; index++)
        if (report.refused_mask & (1u << index))
            ESP_LOGW(TAG, "%s is not armed: %s", s_registry.sources[index].name, wake_refusal_name((wake_refusal_t) report.refused_reason[index]));
    return report.may_sleep;
}

bool panel_wake_allowed(bool below_floor, const char *wake_off, char *out, size_t size)
{
    wake_policy_t policy = deep_policy(0, below_floor, wake_off);
    uint16_t allowed = wake_allowed_mask(&s_registry, SLEEP_MODE_DEEP, &policy);
    size_t used = 0;
    if (!size) return false;
    out[0] = '\0';
    for (int index = 0; index < s_registry.count; index++) {
        if (!(allowed & (1u << index))) continue;
        int wrote = snprintf(out + used, size - used, "%s%s", used ? "," : "", s_registry.sources[index].name);
        if (wrote < 0 || (size_t) wrote >= size - used) {
            out[0] = '\0';
            return false;
        }
        used += (size_t) wrote;
    }
    return true;
}

power_wake_t panel_wake_cause(const char **source, int *pin)
{
    wake_hardware_cause_t cause = { 0 };
    cause.causes = board_wake_causes(&cause.pin_mask);
    wake_event_t event;
    bool found = wake_cause_resolve(&s_registry, &cause, SLEEP_MODE_DEEP, &event);
    *source = found && event.source_index != WAKE_SOURCE_TIMER ? wake_source_name(&s_registry, event.source_index) : NULL;
    *pin = found ? event.pin : -1;
    return cause.causes & WAKE_CAUSE_GPIO ? POWER_WAKE_KEY : POWER_WAKE_TIMER;
}
#endif
