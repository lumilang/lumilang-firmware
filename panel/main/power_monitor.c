/* @req PWR-8 @req PWR-10 @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15 */
#include "power_monitor.h"

#include "power_battery.h"

bool power_monitor_sample(power_monitor_t *monitor, uint32_t now_milliseconds)
{
    if (monitor->asked && now_milliseconds - monitor->asked_milliseconds < monitor->chip->gap_milliseconds) {
        return monitor->has_reading;
    }
    power_reading_t reading = { .cells = 1, .percent = POWER_MONITOR_PERCENT_NONE, .charging = -1, .external = -1, .fault = -1 };
    power_read_t read = monitor->chip->read(monitor, &reading);
    if (read == POWER_READ_LATER) {
        return monitor->has_reading;
    }
    monitor->asked = true;
    monitor->asked_milliseconds = now_milliseconds;
    if (read == POWER_READ_DONE) {
        monitor->reading = reading;
        monitor->has_reading = true;
        monitor->failures = 0;
    } else if (++monitor->failures >= POWER_MONITOR_FAILURES_MAX) {
        monitor->failures = POWER_MONITOR_FAILURES_MAX;
        monitor->has_reading = false;
    }
    return monitor->has_reading;
}

void power_monitor_report(const power_monitor_t *monitor, power_report_t *report)
{
    const power_reading_t *reading = &monitor->reading;
    if (!monitor->has_reading) {
        return;
    }
#if POWER_CHARGER
    if (reading->external >= 0) report->external = reading->external;   /* else what a status pin said stands */
    if (reading->fault >= 0) report->fault = reading->fault;
#endif
    uint16_t cell_millivolts = (uint16_t) (reading->millivolts / reading->cells);
    if (!power_battery_is_cell(cell_millivolts)) {   /* a bus with no pack on it reads 0 V */
        return;
    }
    report->has_battery = true;
    report->battery_millivolts = reading->millivolts;
    report->battery_percent = reading->percent != POWER_MONITOR_PERCENT_NONE ? reading->percent
                                                                              : power_battery_percent(POWER_CHEMISTRY_LIPO, cell_millivolts);
    report->has_current = reading->has_current;
    report->battery_milliamperes = reading->milliamperes;
#if POWER_CHARGER
    if (reading->charging >= 0) report->charging = reading->charging;
#endif
}
