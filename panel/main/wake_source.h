#pragma once
/*
 * Wake sources per sleep mode: a registry of the sources a board declares, which of them each mode arms, which one a
 * wake came from and what the wake does. Pure logic, no IDF and no NVS: the hardware is the per-class ops table
 * (board_io in the firmware, panel/test/fake_wake_hardware.c in tests).
 * @req PWR-9
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

typedef enum { SLEEP_MODE_ACTIVE, SLEEP_MODE_DISPLAY_OFF, SLEEP_MODE_LIGHT, SLEEP_MODE_DEEP,
               SLEEP_MODE_HIBERNATE, SLEEP_MODE_POWER_OFF_ALARM, SLEEP_MODE_COUNT } sleep_mode_t;
typedef enum { WAKE_CLASS_TIMER, WAKE_CLASS_GPIO, WAKE_CLASS_TOUCH, WAKE_CLASS_CONTROL, WAKE_CLASS_SERIAL,
               WAKE_CLASS_NETWORK, WAKE_CLASS_EXPANDER, WAKE_CLASS_PMIC, WAKE_CLASS_RTC_ALARM,
               WAKE_CLASS_MOTION, WAKE_CLASS_PRESENCE, WAKE_CLASS_VOICE, WAKE_CLASS_ULP,
               WAKE_CLASS_TOUCH_PAD, WAKE_CLASS_COUNT } wake_class_t;
typedef enum { WAKE_ACTION_CHECK_IN, WAKE_ACTION_CONSUME_PRESS, WAKE_ACTION_DISPLAY_ON, WAKE_ACTION_SERVICE_LINK,
               WAKE_ACTION_HOLD_AWAKE, WAKE_ACTION_POWER_OFF, WAKE_ACTION_IGNORE, WAKE_ACTION_COUNT } wake_action_t;
typedef enum { WAKE_LEVEL_LOW, WAKE_LEVEL_HIGH, WAKE_LEVEL_EDGE, WAKE_LEVEL_COUNT } wake_level_t;
typedef enum { WAKE_PULL_NONE, WAKE_PULL_UP, WAKE_PULL_DOWN, WAKE_PULL_EXTERNAL, WAKE_PULL_COUNT } wake_pull_t;

/* The same rules as the board check (tools/test_boards.py); panel/test/wake_vectors.json holds the cases both run. */
typedef enum {
    WAKE_STATUS_OK, WAKE_STATUS_REGISTRY_FULL, WAKE_STATUS_NAME, WAKE_STATUS_IMPLICIT_CLASS, WAKE_STATUS_FIELD,
    WAKE_STATUS_ACTION_NOT_ALLOWED, WAKE_STATUS_PIN, WAKE_STATUS_VOICE_MODE, WAKE_STATUS_MODE_NOT_WAKEABLE,
    WAKE_STATUS_PAD_NOT_DEEP, WAKE_STATUS_PAD_NOT_LIGHT, WAKE_STATUS_LEVEL_CONFLICT, WAKE_STATUS_PIN_CLAIMED,
    WAKE_STATUS_COUNT
} wake_status_t;

/* Why an armed mode left a declared source out; never silent. */
typedef enum {
    WAKE_REFUSED_NONE, WAKE_REFUSED_BATTERY_FLOOR, WAKE_REFUSED_NETWORK_OFF, WAKE_REFUSED_VOICE_OFF,
    WAKE_REFUSED_DISABLED, WAKE_REFUSED_HARDWARE, WAKE_REFUSED_COUNT
} wake_refusal_t;

#define WAKE_SOURCE_MAX 8
#define WAKE_SOURCE_NONE 0xFF       /* event.source_index: nothing owns the cause */
#define WAKE_SOURCE_TIMER 0xFE      /* the timer and the control channel need no entry: they are in every registry */
#define WAKE_SOURCE_CONTROL 0xFD
#define WAKE_TIMER_CAP_SECONDS POWER_INTERVAL_MAX_SECONDS
#define WAKE_PIN_MAX 63             /* pin masks are 64 bits */

/* Bits of wake_hardware_cause_t.causes, shared by board_io and the fakes; the core never reads them. */
enum { WAKE_CAUSE_TIMER = 1u << 0, WAKE_CAUSE_GPIO = 1u << 1, WAKE_CAUSE_UART = 1u << 2, WAKE_CAUSE_WIFI = 1u << 3,
       WAKE_CAUSE_SOFTWARE = 1u << 4 };

typedef struct {                        /* one row, const; from the board block or the setup line's wake= */
    const char *name;                   /* "act", "boot", "touch": the id the report and HA show */
    wake_class_t wake_class;
    uint16_t mode_mask;                 /* bit per sleep_mode_t, as the board lists it */
    int16_t pin;                        /* -1: none (serial, network) */
    uint8_t level;                      /* wake_level_t */
    uint8_t pull;                       /* wake_pull_t */
    wake_action_t action;               /* what a wake from this source does; narrows the class's table, never widens it */
} wake_source_config_t;

typedef struct {                        /* what a wake leaves; filled by board_io */
    uint32_t causes;                    /* WAKE_CAUSE_* */
    uint64_t pin_mask;                  /* ext1 / gpio wake status */
    uint32_t detail;                    /* a class's own word: expander or PMIC status */
} wake_hardware_cause_t;

typedef struct {                        /* one per class; a NULL member means nothing to do */
    bool (*arm)(const wake_source_config_t *source, sleep_mode_t mode, uint32_t seconds);   /* seconds: the timer only */
    void (*disarm)(const wake_source_config_t *source, sleep_mode_t mode);
    bool (*owns_cause)(const wake_source_config_t *source, const wake_hardware_cause_t *cause);
    void (*commit)(sleep_mode_t mode);   /* once after the sources of this class that armed: enable them together */
} wake_class_operations_t;

typedef struct {                        /* what the chip can do; generated for the build target (S2) */
    uint16_t class_mode_mask[WAKE_CLASS_COUNT];   /* the modes each class can wake from on this chip */
    uint64_t deep_gpio_mask, light_gpio_mask;
    bool level_per_pin;                 /* ext1: false means one level for every pad in deep sleep */
} wake_target_t;

typedef struct {
    bool battery_floor, network_allowed, voice_enabled;
    uint16_t disabled_mask;             /* bit per registry index: the user's switch-off */
    uint32_t timer_seconds;             /* the wanted timer wake; 0 asks for none */
} wake_policy_t;

typedef struct {
    uint16_t armed_mask, refused_mask;  /* bit per registry index */
    uint8_t refused_reason[WAKE_SOURCE_MAX];   /* wake_refusal_t */
    bool timer_armed, may_sleep;        /* may_sleep: a mode that needs a wake has one; otherwise it is not entered */
    uint32_t timer_seconds;
} wake_arm_report_t;

typedef struct {
    uint8_t source_index;               /* registry index, or WAKE_SOURCE_* */
    wake_class_t wake_class;
    int16_t pin;
    wake_action_t action;               /* the source's own; wake_action_for applies the table */
    uint16_t also_fired_mask;           /* other registry indexes that own the cause: for the log */
} wake_event_t;

typedef struct {
    const wake_target_t *target;
    const wake_class_operations_t *operations_by_class;   /* WAKE_CLASS_COUNT entries */
    wake_source_config_t sources[WAKE_SOURCE_MAX];
    uint8_t count, armed_mode, timer_armed;
    uint16_t armed_mask;
} wake_registry_t;

void wake_registry_start(wake_registry_t *registry, const wake_target_t *target, const wake_class_operations_t *operations_by_class);
/* Copies the row; its name string must outlive the registry. */
wake_status_t wake_registry_add(wake_registry_t *registry, const wake_source_config_t *source);
/* Disarms what the last call armed, then arms the sources `mode` lists that the policy allows, and the timer. The control
 * channel is software and always listening: it needs no arm. */
wake_arm_report_t wake_arm_for_mode(wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy);
/* The sources wake_arm_for_mode would arm, before the hardware has its say; no hardware call. */
uint16_t wake_allowed_mask(const wake_registry_t *registry, sleep_mode_t mode, const wake_policy_t *policy);
/* Registry bits of the comma-separated `names` (a policy's disabled_mask); a name not registered is ignored. */
uint16_t wake_names_mask(const wake_registry_t *registry, const char *names);
void wake_disarm_all(wake_registry_t *registry);   /* what is armed, in the mode it was armed for */
/* First source in board order that lists `sleeping_mode` and owns the cause; then control, then the timer. */
bool wake_cause_resolve(const wake_registry_t *registry, const wake_hardware_cause_t *cause, sleep_mode_t sleeping_mode,
                        wake_event_t *event);
wake_action_t wake_action_for(const wake_event_t *event, sleep_mode_t sleeping_mode);
const char *wake_source_name(const wake_registry_t *registry, uint8_t source_index);
const char *wake_status_name(wake_status_t status);
const char *wake_refusal_name(wake_refusal_t reason);
