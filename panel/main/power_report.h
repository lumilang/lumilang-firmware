#pragma once
/*
 * What a panel says about its power: the retained `up/power` report, the `sleeping` status and when the battery
 * is due. Pure logic, no IDF: the publisher is passed in (cap_mqtt_publish has this shape).
 * @req DEV-38 @req PWR-4
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "power_state.h"

#define POWER_REPORT_JSON_MAX 384
#define POWER_BATTERY_HYSTERESIS 3

typedef bool (*power_publish_function)(const char *leaf, const char *bytes, size_t length, int qos, bool retain);

typedef struct {
    uint32_t wifi_ms;
    uint32_t broker_ms;
    uint32_t render_ms;
    uint32_t total_ms;
} power_timings_t;

typedef struct {
    power_mode_t mode;
    power_wake_t wake;
    uint32_t interval_seconds;
    uint32_t sequence;
    uint32_t config_revision;
    uint32_t revision_seen;
    bool update_refused;   /* the cell was below the rest floor: no update check or download this wake */
    uint64_t document_hash, state_hash;   /* what the glass was built from; 0 until one is known */
    uint8_t failures;
    power_timings_t timings;
    bool has_battery;
    uint16_t battery_millivolts;
    uint8_t battery_percent;
    int8_t charging;   /* -1: no charge pin, so the field is absent */
} power_report_t;

/* False when it does not fit `size`; nothing is half written then. Never carries a credential. */
bool power_report_json(const power_report_t *report, char *out, size_t size);
/* Retained, QoS 1, on `power`. */
bool power_report_publish(const power_report_t *report, power_publish_function publish);
/* Retained `sleeping` on `status`, sent before the clean disconnect that suppresses the last will. */
bool power_status_sleeping(power_publish_function publish);

typedef enum { POWER_BAND_OK, POWER_BAND_LOW, POWER_BAND_CRITICAL } power_band_t;

/* The band a reading is in; entering is at the threshold, leaving needs POWER_BATTERY_HYSTERESIS points more. */
power_band_t power_battery_band(power_band_t previous, uint8_t percent, uint8_t low_percent, uint8_t critical_percent);
/* One call per check-in, battery sampled or not: true on every `every`th, and at once when the band changed. Counts in
 * the record, so a static screen still reports. */
bool power_battery_report_due(power_record_t *record, uint32_t every, power_band_t band);
