/* @req PWR-8 @req HW-172 */
#include "power_monitor.h"

#include <string.h>

#include "power_battery.h"

bool power_monitor_start(power_monitor_t *monitor, const board_io_part_t *part, const power_monitor_io_t *io)
{
    uint16_t manufacturer = 0;
    memset(monitor, 0, sizeof *monitor);
    if (!part || part->chip != BOARD_IO_PART_INA226 || !io->read_register(io->context, POWER_MONITOR_REGISTER_MANUFACTURER, &manufacturer)
        || manufacturer != POWER_MONITOR_MANUFACTURER_ID) {
        return false;
    }
    monitor->part = *part;
    monitor->started = true;
    return true;
}

uint16_t power_monitor_bus_millivolts(uint16_t raw)
{
    return (uint16_t) (((uint32_t) (raw & 0x7FFF) * 5u + 2u) / 4u);
}

int32_t power_monitor_shunt_milliamperes(int16_t raw, int32_t shunt_resistance)
{
    int32_t nanovolts = (int32_t) raw * 2500;   /* nanovolts over micro-ohms is milliamperes */
    int32_t half = nanovolts < 0 ? -shunt_resistance / 2 : shunt_resistance / 2;
    return (nanovolts + half) / shunt_resistance;
}

bool power_monitor_sample(power_monitor_t *monitor, const power_monitor_io_t *io)
{
    uint16_t bus = 0, shunt = 0;
    if (!monitor->started) {
        return false;
    }
    if (!io->read_register(io->context, POWER_MONITOR_REGISTER_BUS, &bus) || !io->read_register(io->context, POWER_MONITOR_REGISTER_SHUNT, &shunt)) {
        if (++monitor->failures >= POWER_MONITOR_FAILURES_MAX) {
            monitor->has_reading = false;
        }
        return monitor->has_reading;
    }
    const int32_t *values = monitor->part.values;
    monitor->failures = 0;
    monitor->has_reading = true;
    monitor->millivolts = power_monitor_bus_millivolts(bus);
    monitor->milliamperes = values[BOARD_IO_INA226_ORIENTATION]
        * power_monitor_shunt_milliamperes((int16_t) shunt, values[BOARD_IO_INA226_SHUNT_RESISTANCE]);
    return true;
}

void power_monitor_report(const power_monitor_t *monitor, power_report_t *report)
{
    if (!monitor->has_reading) {
        return;
    }
    const int32_t *values = monitor->part.values;
    report->has_battery = true;
    report->battery_millivolts = monitor->millivolts;
    report->battery_percent = power_battery_percent(POWER_CHEMISTRY_LIPO, (uint16_t) (monitor->millivolts / values[BOARD_IO_INA226_CELLS]));
    report->has_current = values[BOARD_IO_INA226_ORIENTATION] != 0;
    report->battery_milliamperes = monitor->milliamperes;
}
