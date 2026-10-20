/* @req PWR-9 */
#include "fake_wake_hardware.h"

#define CALLS_MAX 64

static fake_wake_call_t s_calls[CALLS_MAX];
static size_t s_call_count;
static bool s_fail_arm[WAKE_CLASS_COUNT];
static size_t s_commit_count;

static void note(bool armed, const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    if (s_call_count < CALLS_MAX) s_calls[s_call_count++] = (fake_wake_call_t) { armed, source->wake_class, source->pin, mode, seconds };
}

static bool arm(const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds)
{
    note(true, source, mode, seconds);
    return !s_fail_arm[source->wake_class];
}

static void disarm(const wake_source_config_t *source, sleep_mode_t mode)
{
    note(false, source, mode, 0);
}

static void commit(sleep_mode_t mode)
{
    (void) mode;
    s_commit_count++;
}

static bool owns_timer(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    (void) source;
    return (cause->causes & WAKE_CAUSE_TIMER) != 0;
}

static bool owns_pin(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    return (cause->causes & WAKE_CAUSE_GPIO) && (cause->pin_mask >> source->pin & 1u);
}

static bool owns_uart(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    (void) source;
    return (cause->causes & WAKE_CAUSE_UART) != 0;
}

static bool owns_wifi(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    (void) source;
    return (cause->causes & WAKE_CAUSE_WIFI) != 0;
}

static bool owns_software(const wake_source_config_t *source, const wake_hardware_cause_t *cause)
{
    (void) source;
    return (cause->causes & WAKE_CAUSE_SOFTWARE) != 0;
}

#define PIN_OPERATIONS { arm, disarm, owns_pin, commit }
#define UNBUILT_OPERATIONS { arm, disarm, NULL }

const wake_class_operations_t fake_wake_operations[WAKE_CLASS_COUNT] = {
    [WAKE_CLASS_TIMER] = { arm, disarm, owns_timer },
    [WAKE_CLASS_GPIO] = PIN_OPERATIONS,
    [WAKE_CLASS_TOUCH] = PIN_OPERATIONS,
    [WAKE_CLASS_CONTROL] = { NULL, NULL, owns_software },   /* a software event: nothing to arm */
    [WAKE_CLASS_SERIAL] = { arm, disarm, owns_uart },
    [WAKE_CLASS_NETWORK] = { arm, disarm, owns_wifi },
    [WAKE_CLASS_EXPANDER] = UNBUILT_OPERATIONS,
    [WAKE_CLASS_PMIC] = PIN_OPERATIONS,
    [WAKE_CLASS_RTC_ALARM] = UNBUILT_OPERATIONS,
    [WAKE_CLASS_MOTION] = UNBUILT_OPERATIONS,
    [WAKE_CLASS_PRESENCE] = UNBUILT_OPERATIONS,
    [WAKE_CLASS_VOICE] = { arm, disarm, owns_software },
    [WAKE_CLASS_ULP] = UNBUILT_OPERATIONS,
    [WAKE_CLASS_TOUCH_PAD] = PIN_OPERATIONS,
};

void fake_wake_reset(void)
{
    s_call_count = s_commit_count = 0;
    for (int index = 0; index < WAKE_CLASS_COUNT; index++) s_fail_arm[index] = false;
}

size_t fake_wake_call_count(void)
{
    return s_call_count;
}

const fake_wake_call_t *fake_wake_call(size_t index)
{
    return &s_calls[index];
}

void fake_wake_fail_arm(wake_class_t wake_class, bool fail)
{
    s_fail_arm[wake_class] = fail;
}

size_t fake_wake_commit_count(void)
{
    return s_commit_count;
}
