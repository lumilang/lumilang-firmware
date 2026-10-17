/* @req DEV-38 @req PWR-4 */
#include "power_report.h"

#include <stdio.h>
#include <string.h>

static const char *const MODE_NAMES[] = { "off", "light", "deep" };
static const char *const WAKE_NAMES[] = { "first", "timer", "key" };

bool power_report_json(const power_report_t *report, char *out, size_t size)
{
    char battery[64] = "";
    if (report->has_battery) {
        int used = snprintf(battery, sizeof battery, ",\"batt\":{\"mv\":%u,\"pct\":%u", report->battery_millivolts, report->battery_percent);
        if (report->charging >= 0) used += snprintf(battery + used, sizeof battery - (size_t) used, ",\"chg\":%s", report->charging ? "true" : "false");
        snprintf(battery + used, sizeof battery - (size_t) used, "}");
    }
    char failures[24] = "";
    if (report->failures) snprintf(failures, sizeof failures, ",\"fail\":%u", report->failures);
    char refused[24] = "";
    if (report->update_refused) snprintf(refused, sizeof refused, ",\"upd\":\"low_battery\"");
    char seen[64] = "";
    if (report->document_hash && report->state_hash)
        snprintf(seen, sizeof seen, ",\"seen\":{\"doc\":\"%016llx\",\"state\":\"%016llx\"}",
                 (unsigned long long) report->document_hash, (unsigned long long) report->state_hash);
    int length = snprintf(out, size,
                          "{\"v\":1,\"mode\":\"%s\",\"interval_s\":%u,\"seq\":%u,\"wake\":\"%s\",\"cfg_rev\":%u,\"rev_seen\":%u%s%s%s,"
                          "\"t_ms\":{\"wifi\":%u,\"broker\":%u,\"render\":%u,\"total\":%u}%s}",
                          MODE_NAMES[report->mode], (unsigned) report->interval_seconds, (unsigned) report->sequence,
                          WAKE_NAMES[report->wake], (unsigned) report->config_revision, (unsigned) report->revision_seen, seen, refused, failures,
                          (unsigned) report->timings.wifi_ms, (unsigned) report->timings.broker_ms,
                          (unsigned) report->timings.render_ms, (unsigned) report->timings.total_ms, battery);
    if (length < 0 || (size_t) length >= size) {
        if (size) out[0] = '\0';
        return false;
    }
    return true;
}

bool power_report_publish(const power_report_t *report, power_publish_function publish)
{
    char json[POWER_REPORT_JSON_MAX];
    return power_report_json(report, json, sizeof json) && publish("power", json, strlen(json), 1, true);
}

bool power_status_sleeping(power_publish_function publish)
{
    return publish("status", "sleeping", 8, 1, true);
}

power_band_t power_battery_band(power_band_t previous, uint8_t percent, uint8_t low_percent, uint8_t critical_percent)
{
    if (percent < critical_percent) return POWER_BAND_CRITICAL;
    if (previous == POWER_BAND_CRITICAL && percent < critical_percent + POWER_BATTERY_HYSTERESIS) return POWER_BAND_CRITICAL;
    if (percent < low_percent) return POWER_BAND_LOW;
    if (previous != POWER_BAND_OK && percent < low_percent + POWER_BATTERY_HYSTERESIS) return POWER_BAND_LOW;
    return POWER_BAND_OK;
}

bool power_battery_report_due(power_record_t *record, uint32_t every, power_band_t band)
{
    bool crossed = record->battery_band != band;
    if (record->wakes_since_battery < UINT8_MAX) record->wakes_since_battery++;
    bool due = crossed || record->wakes_since_battery >= every;
    if (due) record->wakes_since_battery = 0;
    record->battery_band = (uint8_t) band;
    power_record_seal(record);
    return due;
}
