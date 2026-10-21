#pragma once
/*
 * The retained `dn/config/power` message: parsed, clamped and admitted key by key by origin and counter (PRO-7's
 * rule, restated for these keys). Pure logic, no IDF: panel/test/test_power_wire.c asks it with cc.
 * @req PWR-3 @req DEV-38 @req PWR-9
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

#define POWER_INTERVAL_DEFAULT_SECONDS 900
#define POWER_EVERY_DEFAULT 4
#define POWER_LOW_DEFAULT_PERCENT 20
#define POWER_CRITICAL_DEFAULT_PERCENT 8
#define POWER_FACTOR_MAX 4
#define POWER_WAKE_OFF_MAX 8
#define POWER_WAKE_OFF_TEXT 72   /* eight ids of up to eight characters, their commas and the terminator */

/* The keys that carry a stamp each; a nested object is one key. */
typedef enum {
    POWER_KEY_SLEEP,
    POWER_KEY_INTERVAL,
    POWER_KEY_EVERY,
    POWER_KEY_CHANGE_ONLY,
    POWER_KEY_UPDATE_CHECK,
    POWER_KEY_NIGHT,
    POWER_KEY_LOW,
    POWER_KEY_CRITICAL,
    POWER_KEY_WAKE_OFF,
    POWER_KEY_COUNT
} power_key_t;

/* origin 0: no stamp held. Origins by rank: e (editor), p (panel), m (mcp), then any other letter (Home Assistant). */
typedef struct {
    char origin;
    uint16_t counter;
} power_stamp_t;

typedef struct {
    power_mode_t mode;
    uint32_t interval_seconds;
    uint32_t battery_every;
    bool change_only;
    uint32_t update_check_seconds;
    bool night_enabled;
    uint16_t night_from_minute;
    uint16_t night_to_minute;
    uint32_t night_interval_seconds;
    uint8_t low_percent;
    uint8_t low_interval_factor;
    uint8_t critical_percent;
    char wake_off[POWER_WAKE_OFF_TEXT];   /* the declared wake sources left unarmed, comma-separated */
    uint32_t revision;
    uint16_t clock;
    power_stamp_t stamps[POWER_KEY_COUNT];
} power_config_t;

typedef enum {
    POWER_CONFIG_APPLIED,
    POWER_CONFIG_STALE,      /* every key it named was already held or older: nothing changed */
    POWER_CONFIG_DROPPED,    /* a key named an older stamp than the one held: the whole message is dropped */
    POWER_CONFIG_MALFORMED   /* not a JSON object, or cut short: nothing changed */
} power_config_result_t;

/* Sleep off, 900 s, report every 4 wakes, change only, update check hourly, low 20 %, critical 8 %. */
void power_config_defaults(power_config_t *config);
/* An unknown key is ignored, an out-of-range value is clamped and a value of the wrong type skips its key. A key with
 * no stamp of its own takes the message's `~o` and `~n`, and one with neither is newer than anything held. */
power_config_result_t power_config_parse(power_config_t *config, const char *json, size_t length);
/* A change made at the panel: stamped `p` with the next counter. False for a key that is not a single value. */
bool power_config_set_local(power_config_t *config, power_key_t key, uint32_t value);
/* The wake length the config asks for at `minute_of_day` (1440 or more: the time is unknown, so no night schedule), then
 * the low-battery factor. */
uint32_t power_config_interval(const power_config_t *config, uint32_t minute_of_day, bool battery_low);

#define POWER_CONFIG_JSON_MAX 600
/* The config as `dn/config/power` would carry it, so power_config_parse() reads it back. only_stamped keeps what was
 * ever set, with its stamps, for storage; otherwise every key, for a person. False when it does not fit. */
bool power_config_json(const power_config_t *config, bool only_stamped, char *out, size_t size);
