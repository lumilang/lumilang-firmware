/* @req DEV-38 @req PWR-4 @req PWR-7 @req PWR-8 @req PWR-9 @req PWR-12 @req PWR-13 @req PWR-14 */
#include "power_report.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const MODE_NAMES[] = { "off", "light", "deep" };
static const char *const WAKE_NAMES[] = { "first", "timer", "key" };
static const char *const KIND_NAMES[] = { "skipped", "partial", "full" };
static const char *const LEASE_NAMES[POWER_LEASE_COUNT] = {   /* power_state.h's bit order */
    "unconfirmed", "transfer", "setup", "characterisation", "console", "hold", "interaction", "startup" };

bool power_lease_names(uint32_t leases, char *out, size_t size)
{
    size_t used = 0;
    if (!size) return false;
    out[0] = '\0';
    for (int slot = 0; slot < POWER_LEASE_COUNT; slot++) {
        if (!(leases & (1u << slot))) continue;
        int wrote = snprintf(out + used, size - used, "%s%s", used ? "+" : "", LEASE_NAMES[slot]);
        if (wrote < 0 || (size_t) wrote >= size - used) {
            out[0] = '\0';
            return false;
        }
        used += (size_t) wrote;
    }
    return true;
}

/* The report is written where it ends up; `used` runs past `size` when it does not fit, and the caller checks once. */
typedef struct {
    char *out;
    size_t size;
    size_t used;
} sink_t;

static void put(sink_t *sink, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void put(sink_t *sink, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int wrote = vsnprintf(sink->used < sink->size ? sink->out + sink->used : NULL, sink->used < sink->size ? sink->size - sink->used : 0,
                          format, arguments);
    va_end(arguments);
    sink->used += wrote > 0 ? (size_t) wrote : 0;
}

static void put_optional_timings(sink_t *sink, const power_timings_t *timings)
{
    if (timings->radio_ms) put(sink, ",\"radio\":%u", (unsigned) timings->radio_ms);
    if (timings->association_ms) put(sink, ",\"assoc\":%u", (unsigned) timings->association_ms);
    if (timings->acknowledged_ms) put(sink, ",\"ack\":%u", (unsigned) timings->acknowledged_ms);
}

void power_draws_begin(power_draws_t *draws, uint32_t hash, uint32_t at_ms, power_refresh_t kind)
{
    uint32_t index = draws->total++;
    draws->open = -1;
    if (index >= POWER_DRAWS_MAX) return;
    draws->entries[index] = (power_draw_t) { hash, at_ms, 0, kind };
    if (kind != POWER_REFRESH_NONE) draws->open = (int) index;
}

void power_draws_end(power_draws_t *draws, uint32_t now_ms)
{
    int index = draws->open;
    if (index < 0) return;
    draws->entries[index].duration_ms = now_ms - draws->entries[index].at_ms;
    draws->open = -1;
}

static void put_draws(sink_t *sink, const power_draws_t *draws)
{
    if (!draws || !draws->total) return;
    uint32_t shown = draws->total < POWER_DRAWS_MAX ? draws->total : POWER_DRAWS_MAX;
    uint32_t more = draws->total - shown;
    put(sink, ",\"draws\":[");
    for (uint32_t index = 0; index < shown; index++) {
        const power_draw_t *draw = &draws->entries[index];
        put(sink, "%s{\"h\":\"%08x\",\"k\":\"%s\",\"at\":%u,\"ms\":%u}", index ? "," : "", (unsigned) draw->hash,
            KIND_NAMES[draw->kind], (unsigned) draw->at_ms, (unsigned) draw->duration_ms);
    }
    put(sink, "]");
    if (more) put(sink, ",\"draws_more\":%u", (unsigned) more);
}

/* `wake_src` and the ids of "a,b" as `wake_allowed` ["a","b"]: wake-source ids, so no escaping. */
static void put_wake(sink_t *sink, const power_report_t *report)
{
    if (report->wake_source) put(sink, ",\"wake_src\":\"%s\"", report->wake_source);
    if (!report->wake_allowed) return;
    put(sink, ",\"wake_allowed\":[");
    for (const char *name = report->wake_allowed; *name; ) {
        int length = (int) strcspn(name, ",");
        put(sink, "%s\"%.*s\"", name == report->wake_allowed ? "" : ",", length, name);
        name += length + (name[length] == ',');
    }
    put(sink, "]");
}

#if POWER_CHARGER
power_charge_t power_charge_state(int charging, int external, int fault)
{
    if (fault == 1) return POWER_CHARGE_FAULT;
    if (charging == 1) return POWER_CHARGE_CHARGING;
    if (external < 0) return charging < 0 ? POWER_CHARGE_NONE : POWER_CHARGE_IDLE;
    if (!external) return POWER_CHARGE_BATTERY;
    return charging < 0 ? POWER_CHARGE_EXTERNAL : POWER_CHARGE_FULL;
}

uint8_t power_charge_glass_state(power_charge_t charge, uint8_t otherwise)
{
    static const uint8_t STATES[POWER_CHARGE_COUNT] = { 0, 1, 2, 3, 0, 4, 4 };
    return charge ? STATES[charge] : otherwise;
}

static power_charge_t charge_of(const power_report_t *report)
{
    return power_charge_state(report->charging, report->external, report->fault);
}
#endif

#if POWER_CHARGER
/* What a charger says, each key only where something can tell; `lead` comes before the first. */
static void put_charger(sink_t *sink, const power_report_t *report, const char *lead)
{
    const struct { const char *key; int8_t fact; } FACTS[] = { { "chg", report->charging }, { "ext", report->external }, { "fault", report->fault } };
    for (size_t index = 0; index < sizeof FACTS / sizeof FACTS[0]; index++) {
        if (FACTS[index].fact < 0) continue;
        put(sink, "%s\"%s\":%s", lead, FACTS[index].key, FACTS[index].fact ? "true" : "false");
        lead = ",";
    }
}
#endif

/* `batt`: the cell's reading, then the charger's, either alone where the board has only that. */
static void put_battery(sink_t *sink, const power_report_t *report)
{
    if (report->has_battery) {
        put(sink, ",\"batt\":{\"mv\":%u,\"pct\":%u", report->battery_millivolts, report->battery_percent);
        if (report->has_current) put(sink, ",\"ma\":%ld", (long) report->battery_milliamperes);
#if POWER_CHARGER
        put_charger(sink, report, ",");
#endif
        put(sink, "}");
    }
#if POWER_CHARGER
    else if (charge_of(report)) {
        put(sink, ",\"batt\":{");
        put_charger(sink, report, "");
        put(sink, "}");
    }
#endif
}

bool power_report_json(const power_report_t *report, char *out, size_t size)
{
    sink_t sink = { out, size, 0 };
    put(&sink, "{\"v\":1,\"mode\":\"%s\",\"interval_s\":%u,\"seq\":%u,\"wake\":\"%s\",\"cfg_rev\":%u,\"rev_seen\":%u",
        MODE_NAMES[report->mode], (unsigned) report->interval_seconds, (unsigned) report->sequence, WAKE_NAMES[report->wake],
        (unsigned) report->config_revision, (unsigned) report->revision_seen);
    if (report->document_hash && report->state_hash)
        put(&sink, ",\"seen\":{\"doc\":\"%016llx\",\"state\":\"%016llx\"}", (unsigned long long) report->document_hash,
            (unsigned long long) report->state_hash);
    if (report->update_refused) put(&sink, ",\"upd\":\"low_battery\"");
    if (report->failures) put(&sink, ",\"fail\":%u", report->failures);
    put_wake(&sink, report);
    if (report->boot_ms) put(&sink, ",\"boot_ms\":%u", (unsigned) report->boot_ms);
    if (report->lease && report->lease[0]) put(&sink, ",\"lease\":\"%s\"", report->lease);
    put_draws(&sink, report->draws);
    put(&sink, ",\"t_ms\":{\"wifi\":%u,\"broker\":%u,\"render\":%u,\"total\":%u", (unsigned) report->timings.wifi_ms,
        (unsigned) report->timings.broker_ms, (unsigned) report->timings.render_ms, (unsigned) report->timings.total_ms);
    put_optional_timings(&sink, &report->timings);
    put(&sink, "}");
    put_battery(&sink, report);
    put(&sink, "}");
    if (sink.used >= size) {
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

/* -1 draining, 1 charging, 0 still or unknown. */
static int8_t current_sign(const power_report_t *reading)
{
    if (!reading->has_battery || !reading->has_current) return 0;
    return (int8_t) ((reading->battery_milliamperes > 0) - (reading->battery_milliamperes < 0));
}

static bool drifted(const power_awake_t *awake, const power_report_t *reading)
{
    if (!reading->has_battery) return false;
    if (abs((int) reading->battery_percent - (int) awake->percent) >= POWER_BATTERY_HYSTERESIS) return true;
    if (!reading->has_current) return false;
    long long moved = llabs((long long) reading->battery_milliamperes - awake->milliamperes);
    return moved >= POWER_AWAKE_CURRENT_FLOOR_MILLIAMPERES && moved * 100 >= POWER_AWAKE_CURRENT_PERCENT * llabs((long long) awake->milliamperes);
}

bool power_awake_due(power_awake_t *awake, const power_report_t *reading, power_band_t band, uint32_t now_ms)
{
    int8_t sign = current_sign(reading);
    if (sign == awake->sign || sign != awake->pending_sign) {
        awake->pending_sign = sign;
        awake->pending_since_ms = now_ms;
    }
    if (!awake->sent) return true;
    uint32_t since = now_ms - awake->sent_ms;
    if (since < POWER_AWAKE_SPACING_MS) return false;
    bool turned = sign != awake->sign && now_ms - awake->pending_since_ms >= POWER_AWAKE_AGREEMENT_MS;
    if (reading->has_battery != awake->has_battery || band != awake->band || turned) return true;
#if POWER_CHARGER
    if (charge_of(reading) != awake->charge) return true;
#endif
    return since >= POWER_AWAKE_PERIOD_MS && drifted(awake, reading);
}

void power_awake_sent(power_awake_t *awake, const power_report_t *reading, power_band_t band, uint32_t now_ms)
{
    int8_t sign = current_sign(reading);
    *awake = (power_awake_t) {
        .sent = true, .has_battery = reading->has_battery, .percent = reading->battery_percent, .band = (uint8_t) band,
        .sign = sign, .pending_sign = sign, .milliamperes = reading->battery_milliamperes, .sent_ms = now_ms, .pending_since_ms = now_ms,
    };
#if POWER_CHARGER
    awake->charge = charge_of(reading);
#endif
}
