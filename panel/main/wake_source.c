/* @req PWR-9 */
#include "wake_source.h"

#include <string.h>

#define BIT_OF(value) (1u << (value))
#define AWAKE_MODES (BIT_OF(SLEEP_MODE_ACTIVE) | BIT_OF(SLEEP_MODE_DISPLAY_OFF))
#define SLEEP_MODES (BIT_OF(SLEEP_MODE_LIGHT) | BIT_OF(SLEEP_MODE_DEEP) | BIT_OF(SLEEP_MODE_HIBERNATE) | BIT_OF(SLEEP_MODE_POWER_OFF_ALARM))
#define DEEP_MODES (SLEEP_MODES & ~BIT_OF(SLEEP_MODE_LIGHT))
#define ACTION_BIT(action) BIT_OF(WAKE_ACTION_##action)

/* The actions a class may have: a board narrows within its class's row, never beyond it. */
static const uint8_t ALLOWED_ACTIONS[WAKE_CLASS_COUNT] = {
    [WAKE_CLASS_TIMER] = ACTION_BIT(CHECK_IN) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_GPIO] = ACTION_BIT(CONSUME_PRESS) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(HOLD_AWAKE) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_TOUCH] = ACTION_BIT(CONSUME_PRESS) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_CONTROL] = ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_SERIAL] = ACTION_BIT(HOLD_AWAKE) | ACTION_BIT(SERVICE_LINK) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_NETWORK] = ACTION_BIT(SERVICE_LINK) | ACTION_BIT(CHECK_IN) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_EXPANDER] = ACTION_BIT(CONSUME_PRESS) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(CHECK_IN) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_PMIC] = ACTION_BIT(CONSUME_PRESS) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(POWER_OFF) | ACTION_BIT(CHECK_IN) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_RTC_ALARM] = ACTION_BIT(CHECK_IN) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_MOTION] = ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_PRESENCE] = ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_VOICE] = ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_ULP] = ACTION_BIT(CHECK_IN) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
    [WAKE_CLASS_TOUCH_PAD] = ACTION_BIT(CONSUME_PRESS) | ACTION_BIT(DISPLAY_ON) | ACTION_BIT(IGNORE),
};

static const wake_source_config_t TIMER_SOURCE = { "timer", WAKE_CLASS_TIMER, SLEEP_MODES, -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_CHECK_IN };
static const wake_source_config_t CONTROL_SOURCE = { "control", WAKE_CLASS_CONTROL, BIT_OF(SLEEP_MODE_DISPLAY_OFF), -1, WAKE_LEVEL_EDGE, WAKE_PULL_NONE, WAKE_ACTION_DISPLAY_ON };

static bool uses_pin(wake_class_t wake_class)
{
    switch (wake_class) {
    case WAKE_CLASS_GPIO: case WAKE_CLASS_TOUCH: case WAKE_CLASS_EXPANDER: case WAKE_CLASS_PMIC:
    case WAKE_CLASS_RTC_ALARM: case WAKE_CLASS_MOTION: case WAKE_CLASS_PRESENCE: case WAKE_CLASS_TOUCH_PAD:
        return true;
    default:
        return false;
    }
}

static bool is_key(wake_class_t wake_class)
{
    return wake_class == WAKE_CLASS_GPIO || wake_class == WAKE_CLASS_PMIC;
}

void wake_registry_start(wake_registry_t *registry, const wake_target_t *target, const wake_class_operations_t *operations_by_class)
{
    memset(registry, 0, sizeof *registry);
    registry->target = target;
    registry->operations_by_class = operations_by_class;
}

static wake_status_t check_fields(const wake_source_config_t *source)
{
    if (!source->name || !source->name[0]) return WAKE_STATUS_NAME;
    if ((unsigned) source->wake_class >= WAKE_CLASS_COUNT) return WAKE_STATUS_FIELD;
    if (source->wake_class == WAKE_CLASS_TIMER || source->wake_class == WAKE_CLASS_CONTROL) return WAKE_STATUS_IMPLICIT_CLASS;
    if (!source->mode_mask || source->mode_mask >= BIT_OF(SLEEP_MODE_COUNT) || source->level >= WAKE_LEVEL_COUNT ||
        source->pull >= WAKE_PULL_COUNT || (unsigned) source->action >= WAKE_ACTION_COUNT) return WAKE_STATUS_FIELD;
    if (!(ALLOWED_ACTIONS[source->wake_class] & BIT_OF(source->action))) return WAKE_STATUS_ACTION_NOT_ALLOWED;
    return WAKE_STATUS_OK;
}

/* A pad class needs a pin unless it is read by polling while awake (touch); any other class has none. */
static wake_status_t check_pin(const wake_source_config_t *source)
{
    if (source->pin < -1 || source->pin > WAKE_PIN_MAX) return WAKE_STATUS_PIN;
    bool awake_only = !(source->mode_mask & ~AWAKE_MODES);
    bool poll_class = source->wake_class != WAKE_CLASS_GPIO && source->wake_class != WAKE_CLASS_TOUCH_PAD;
    if (uses_pin(source->wake_class)) return source->pin < 0 && !(awake_only && poll_class) ? WAKE_STATUS_PIN : WAKE_STATUS_OK;
    return source->pin >= 0 ? WAKE_STATUS_PIN : WAKE_STATUS_OK;
}

static bool pad_in(uint64_t mask, int pin)
{
    return (mask >> pin & 1u) != 0;
}

static wake_status_t check_chip(const wake_target_t *target, const wake_source_config_t *source)
{
    if (source->wake_class == WAKE_CLASS_VOICE && (source->mode_mask & ~AWAKE_MODES)) return WAKE_STATUS_VOICE_MODE;
    if (source->mode_mask & ~target->class_mode_mask[source->wake_class]) return WAKE_STATUS_MODE_NOT_WAKEABLE;
    if (source->pin < 0) return WAKE_STATUS_OK;
    if ((source->mode_mask & DEEP_MODES) && !pad_in(target->deep_gpio_mask, source->pin)) return WAKE_STATUS_PAD_NOT_DEEP;
    if ((source->mode_mask & BIT_OF(SLEEP_MODE_LIGHT)) && !pad_in(target->light_gpio_mask, source->pin)) return WAKE_STATUS_PAD_NOT_LIGHT;
    return WAKE_STATUS_OK;
}

static wake_status_t check_others(const wake_registry_t *registry, const wake_source_config_t *source)
{
    for (int index = 0; index < registry->count; index++) {
        const wake_source_config_t *other = &registry->sources[index];
        if (!strcmp(other->name, source->name)) return WAKE_STATUS_NAME;
        if (source->pin >= 0 && other->pin == source->pin) return WAKE_STATUS_PIN_CLAIMED;
        if ((source->mode_mask & DEEP_MODES) && source->pin >= 0 && other->pin >= 0 && (other->mode_mask & DEEP_MODES) &&
            other->level != source->level && !registry->target->level_per_pin) return WAKE_STATUS_LEVEL_CONFLICT;
    }
    return WAKE_STATUS_OK;
}

wake_status_t wake_registry_add(wake_registry_t *registry, const wake_source_config_t *source)
{
    if (registry->count >= WAKE_SOURCE_MAX) return WAKE_STATUS_REGISTRY_FULL;
    wake_status_t status = check_fields(source);
    if (status == WAKE_STATUS_OK) status = check_pin(source);
    if (status == WAKE_STATUS_OK) status = check_chip(registry->target, source);
    if (status == WAKE_STATUS_OK) status = check_others(registry, source);
    if (status == WAKE_STATUS_OK) registry->sources[registry->count++] = *source;
    return status;
}

static bool arm_one(const wake_registry_t *registry, const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    const wake_class_operations_t *operations = &registry->operations_by_class[source->wake_class];
    return !operations->arm || operations->arm(source, mode, seconds);
}

static void disarm_one(const wake_registry_t *registry, const wake_source_config_t *source)
{
    const wake_class_operations_t *operations = &registry->operations_by_class[source->wake_class];
    if (operations->disarm) operations->disarm(source, (sleep_mode_t) registry->armed_mode);
}

void wake_disarm_all(wake_registry_t *registry)
{
    for (int index = 0; index < registry->count; index++)
        if (registry->armed_mask & BIT_OF(index)) disarm_one(registry, &registry->sources[index]);
    if (registry->timer_armed) disarm_one(registry, &TIMER_SOURCE);
    registry->armed_mask = 0;
    registry->timer_armed = 0;
    registry->armed_mode = SLEEP_MODE_ACTIVE;
}

static wake_refusal_t policy_refusal(const wake_source_config_t *source, int index, const wake_policy_t *policy)
{
    if (policy->disabled_mask & BIT_OF(index)) return WAKE_REFUSED_DISABLED;
    if (policy->battery_floor && !is_key(source->wake_class)) return WAKE_REFUSED_BATTERY_FLOOR;
    if (source->wake_class == WAKE_CLASS_NETWORK && !policy->network_allowed) return WAKE_REFUSED_NETWORK_OFF;
    if (source->wake_class == WAKE_CLASS_VOICE && !policy->voice_enabled) return WAKE_REFUSED_VOICE_OFF;
    return WAKE_REFUSED_NONE;
}

/* The timer is in every sleep mode: the wanted interval, the cap below the floor, and the cap when it is the only way up. */
static void arm_timer(wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy, bool others, wake_arm_report_t *report)
{
    if (!(registry->target->class_mode_mask[WAKE_CLASS_TIMER] & BIT_OF(mode))) return;
    uint32_t seconds = policy->battery_floor ? WAKE_TIMER_CAP_SECONDS : policy->timer_seconds;
    if (!seconds && !others) seconds = WAKE_TIMER_CAP_SECONDS;
    if (seconds > WAKE_TIMER_CAP_SECONDS) seconds = WAKE_TIMER_CAP_SECONDS;
    if (!seconds || !arm_one(registry, &TIMER_SOURCE, mode, seconds)) return;
    registry->timer_armed = report->timer_armed = true;
    report->timer_seconds = seconds;
}

/* One arm per source, then one commit per class that armed any: the pads of a class are enabled together. */
static void arm_sources(wake_registry_t *registry, sleep_mode_t mode, uint16_t eligible, wake_arm_report_t *report)
{
    uint32_t classes = 0;
    for (int index = 0; index < registry->count; index++) {
        const wake_source_config_t *source = &registry->sources[index];
        if (!(eligible & BIT_OF(index))) continue;
        if (arm_one(registry, source, mode, 0)) {
            report->armed_mask |= BIT_OF(index);
            classes |= BIT_OF(source->wake_class);
        } else {
            report->refused_mask |= BIT_OF(index);
            report->refused_reason[index] = WAKE_REFUSED_HARDWARE;
        }
    }
    for (int wake_class = 0; wake_class < WAKE_CLASS_COUNT; wake_class++)
        if ((classes & BIT_OF(wake_class)) && registry->operations_by_class[wake_class].commit)
            registry->operations_by_class[wake_class].commit(mode);
}

/* The sources `mode` lists that the policy allows; the others' reasons go into `report`. */
static uint16_t eligible_sources(const wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy, wake_arm_report_t *report)
{
    uint16_t eligible = 0;
    for (int index = 0; index < registry->count; index++) {
        const wake_source_config_t *source = &registry->sources[index];
        if (!(source->mode_mask & BIT_OF(mode))) continue;
        wake_refusal_t reason = policy_refusal(source, index, policy);
        if (reason == WAKE_REFUSED_NONE) {
            eligible |= BIT_OF(index);
        } else {
            report->refused_mask |= BIT_OF(index);
            report->refused_reason[index] = (uint8_t) reason;
        }
    }
    return eligible;
}

uint16_t wake_allowed_mask(const wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy)
{
    wake_arm_report_t ignored;
    memset(&ignored, 0, sizeof ignored);
    return (unsigned) mode < SLEEP_MODE_COUNT ? eligible_sources(registry, mode, policy, &ignored) : 0;
}

uint16_t wake_names_mask(const wake_registry_t *registry, const char *names)
{
    uint16_t mask = 0;
    for (const char *name = names; name && *name; ) {
        size_t length = strcspn(name, ",");
        for (int index = 0; index < registry->count; index++) {
            const char *known = registry->sources[index].name;
            if (strlen(known) == length && !strncmp(known, name, length)) mask |= BIT_OF(index);
        }
        name += length + (name[length] == ',');
    }
    return mask;
}

wake_arm_report_t wake_arm_for_mode(wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy)
{
    wake_arm_report_t report;
    memset(&report, 0, sizeof report);
    wake_disarm_all(registry);
    if ((unsigned) mode >= SLEEP_MODE_COUNT) return report;
    registry->armed_mode = mode;
    uint16_t eligible = eligible_sources(registry, mode, policy, &report);
    arm_timer(registry, mode, policy, eligible != 0, &report);   /* first: a wake source armed later may be the last call before sleep */
    arm_sources(registry, mode, eligible, &report);
    if (!report.armed_mask && !report.timer_armed) arm_timer(registry, mode, policy, false, &report);
    registry->armed_mask = report.armed_mask;
    report.may_sleep = !(BIT_OF(mode) & SLEEP_MODES) || report.armed_mask || report.timer_armed;
    return report;
}

static bool owns(const wake_registry_t *registry, const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    const wake_class_operations_t *operations = &registry->operations_by_class[source->wake_class];
    return operations->owns_cause && operations->owns_cause(source, cause);
}

static void fill_event(wake_event_t *event, uint8_t source_index, const wake_source_config_t *source)
{
    event->source_index = source_index;
    event->wake_class = source->wake_class;
    event->pin = source->pin;
    event->action = source->action;
}

bool wake_cause_resolve(const wake_registry_t *registry, const wake_hardware_cause_t *cause, sleep_mode_t sleeping_mode,
                        wake_event_t *event)
{
    memset(event, 0, sizeof *event);
    event->source_index = WAKE_SOURCE_NONE;
    event->wake_class = WAKE_CLASS_COUNT;
    event->pin = -1;
    event->action = WAKE_ACTION_IGNORE;
    uint16_t fired = 0;
    for (int index = 0; index < registry->count; index++) {
        const wake_source_config_t *source = &registry->sources[index];
        if ((source->mode_mask & BIT_OF(sleeping_mode)) && owns(registry, source, cause)) fired |= BIT_OF(index);
    }
    for (int index = 0; index < registry->count; index++) {
        if (!(fired & BIT_OF(index))) continue;
        fill_event(event, (uint8_t) index, &registry->sources[index]);
        event->also_fired_mask = fired & ~BIT_OF(index);
        return true;
    }
    if (owns(registry, &CONTROL_SOURCE, cause)) fill_event(event, WAKE_SOURCE_CONTROL, &CONTROL_SOURCE);
    else if (owns(registry, &TIMER_SOURCE, cause)) fill_event(event, WAKE_SOURCE_TIMER, &TIMER_SOURCE);
    return event->source_index != WAKE_SOURCE_NONE;
}

wake_action_t wake_action_for(const wake_event_t *event, sleep_mode_t sleeping_mode)
{
    if (sleeping_mode == SLEEP_MODE_ACTIVE) return WAKE_ACTION_IGNORE;
    if (event->wake_class == WAKE_CLASS_CONTROL && sleeping_mode != SLEEP_MODE_DISPLAY_OFF) return WAKE_ACTION_IGNORE;
    return event->action;
}

const char *wake_source_name(const wake_registry_t *registry, uint8_t source_index)
{
    if (source_index < registry->count) return registry->sources[source_index].name;
    return source_index == WAKE_SOURCE_TIMER ? TIMER_SOURCE.name : source_index == WAKE_SOURCE_CONTROL ? CONTROL_SOURCE.name : "none";
}

const char *wake_status_name(wake_status_t status)
{
    static const char *const names[WAKE_STATUS_COUNT] = {
        "ok", "registry_full", "name", "implicit_class", "field", "action_not_allowed", "pin", "voice_mode",
        "mode_not_wakeable", "pad_not_deep", "pad_not_light", "level_conflict", "pin_claimed" };
    return (unsigned) status < WAKE_STATUS_COUNT ? names[status] : "unknown";
}

const char *wake_refusal_name(wake_refusal_t reason)
{
    static const char *const names[WAKE_REFUSED_COUNT] = { "none", "battery_floor", "network_off", "voice_off", "disabled", "hardware" };
    return (unsigned) reason < WAKE_REFUSED_COUNT ? names[reason] : "unknown";
}
