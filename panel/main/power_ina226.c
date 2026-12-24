/* @req PWR-8 @req HW-172 */
#include "power_ina226.h"

#include "power_monitor.h"

static const uint16_t AVERAGES[8] = { 1, 4, 16, 64, 128, 256, 512, 1024 };   /* AVG (table 7-3) */
static const uint16_t CONVERSION_MICROSECONDS[8] = { 140, 204, 332, 588, 1100, 2116, 4156, 8244 };   /* VBUSCT, VSHCT (7-4, 7-5) */

uint32_t power_ina226_conversion_microseconds(uint16_t configuration)
{
    uint32_t bus = CONVERSION_MICROSECONDS[(configuration >> 6) & 7], shunt = CONVERSION_MICROSECONDS[(configuration >> 3) & 7];
    return (bus + shunt) * AVERAGES[(configuration >> 9) & 7] + POWER_INA226_RECOVERY_MICROSECONDS;
}

uint16_t power_ina226_bus_millivolts(uint16_t raw)
{
    return (uint16_t) (((uint32_t) (raw & 0x7FFF) * 5u + 2u) / 4u);
}

int32_t power_ina226_shunt_milliamperes(int16_t raw, int32_t shunt_resistance)
{
    int32_t nanovolts = (int32_t) raw * 2500;   /* nanovolts over micro-ohms is milliamperes */
    int32_t half = nanovolts < 0 ? -shunt_resistance / 2 : shunt_resistance / 2;
    return (nanovolts + half) / shunt_resistance;
}

/* A part in another mode, a sleep's power-down among them, is set converting and waited on for one conversion: a write leaves
 * the old values in place until it completes. */
static bool ina226_start(power_monitor_t *monitor)
{
    uint16_t manufacturer = 0, configuration = 0;
    if (!i2c_part_read_word(monitor->part, POWER_INA226_REGISTER_MANUFACTURER, &manufacturer) || manufacturer != POWER_INA226_MANUFACTURER_ID
        || !i2c_part_read_word(monitor->part, POWER_INA226_REGISTER_CONFIGURATION, &configuration)) {
        return false;
    }
    if ((configuration & POWER_INA226_MODE_MASK) == POWER_INA226_MODE_CONTINUOUS) {
        return true;
    }
    configuration = (uint16_t) ((configuration & ~POWER_INA226_MODE_MASK) | POWER_INA226_MODE_CONTINUOUS);
    if (!i2c_part_write_word(monitor->part, POWER_INA226_REGISTER_CONFIGURATION, configuration)) {
        return false;
    }
    power_monitor_wait(power_ina226_conversion_microseconds(configuration));
    return true;
}

static power_read_t ina226_read(power_monitor_t *monitor, power_reading_t *reading)
{
    const int32_t *values = monitor->entry->values;
    uint16_t bus = 0, shunt = 0;
    if (!i2c_part_read_word(monitor->part, POWER_INA226_REGISTER_BUS, &bus) || !i2c_part_read_word(monitor->part, POWER_INA226_REGISTER_SHUNT, &shunt)) {
        return POWER_READ_FAILED;
    }
    reading->millivolts = power_ina226_bus_millivolts(bus);
    reading->cells = (uint8_t) values[BOARD_IO_INA226_CELLS];
    reading->has_current = values[BOARD_IO_INA226_ORIENTATION] != 0;
    reading->milliamperes = values[BOARD_IO_INA226_ORIENTATION]
        * power_ina226_shunt_milliamperes((int16_t) shunt, values[BOARD_IO_INA226_SHUNT_RESISTANCE]);
    return POWER_READ_DONE;
}

/* The other bits kept, or the reset value's when they cannot be read. */
static bool ina226_power_down(power_monitor_t *monitor)
{
    uint16_t configuration = 0;
    if (!i2c_part_read_word(monitor->part, POWER_INA226_REGISTER_CONFIGURATION, &configuration)) configuration = POWER_INA226_CONFIGURATION_RESET;
    configuration = (uint16_t) ((configuration & ~POWER_INA226_MODE_MASK) | POWER_INA226_MODE_POWER_DOWN);
    return i2c_part_write_word(monitor->part, POWER_INA226_REGISTER_CONFIGURATION, configuration);
}

const power_chip_t POWER_INA226 = { BOARD_IO_PART_INA226, false, 0, ina226_start, ina226_read, ina226_power_down };   /* high byte first (7.1) */
