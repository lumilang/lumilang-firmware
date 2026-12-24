/* @req PWR-12. X-Powers' PMICs, which measure the cell and see USB. AXP192 and AXP202: their datasheets' 9.4 and 9.7; AXP2101 and
 * TG28: 6.13.2. The identity register is in no datasheet; every vendor driver reads it. The line's name for any of them opens
 * whichever answers: a Core2 carries an AXP192 or an AXP2101 under one board id. */
#include "power_monitor.h"

#if CONFIG_PANEL_POWER_PMIC
#define SAMPLE_MICROSECONDS 40000   /* AXP192, AXP202: one sample at the power-on 25 Hz (84H); the AXP2101 states no rate */

enum { STATUS = 0x00, IDENTITY = 0x03 };   /* 00H bit 5 VBUS present; 01H follows */

typedef enum { ROW_AXP192, ROW_AXP202, ROW_AXP2101, ROWS } row_t;

static const struct {
    uint8_t identity;
    uint8_t adc_enable, adc_battery;   /* the battery ADCs' enable register and bits */
    uint8_t voltage, gauge;            /* registers; 0 for no gauge */
    uint8_t charge_low_bits;           /* 7BH: 5 on the AXP192, 4 on the AXP202 */
} CHIPS[ROWS] = {
    [ROW_AXP192] = { 0x03, 0x82, 0xC0, 0x78, 0, 5 },
    [ROW_AXP202] = { 0x41, 0x82, 0xC0, 0x78, 0xB9, 4 },
    [ROW_AXP2101] = { 0x4A, 0x30, 0x01, 0x34, 0xA4, 0 },
};
enum { CHARGE_CURRENT = 0x7A, DISCHARGE_CURRENT = 0x7C, AXP2101_GAUGE_ENABLE = 0x18 };

/* The battery ADCs are switched on when they are off, their register's other bits kept: the only write. */
static bool pmic_start(power_monitor_t *monitor)
{
    uint16_t identity = 0, enabled = 0;
    if (!i2c_part_read_word(monitor->part, IDENTITY, &identity)) {
        return false;
    }
    for (monitor->row = 0; monitor->row < ROWS && CHIPS[monitor->row].identity != identity >> 8; monitor->row++) {}
    if (monitor->row == ROWS || !i2c_part_read_word(monitor->part, CHIPS[monitor->row].adc_enable, &enabled)) {
        return false;
    }
    uint8_t adc = (uint8_t) (enabled >> 8), battery = CHIPS[monitor->row].adc_battery;
    if ((adc & battery) != battery) {
        if (!i2c_part_write_byte(monitor->part, CHIPS[monitor->row].adc_enable, adc | battery)) {
            return false;
        }
        if (monitor->row != ROW_AXP2101) power_monitor_wait(SAMPLE_MICROSECONDS);
    }
    return true;
}

/* A register pair as the ADC keeps it: the high 8 bits, then the low `low_bits` of the next register. */
static int adc_value(uint16_t word, int low_bits)
{
    return (word >> 8) << low_bits | (word & ((1 << low_bits) - 1));
}

/* The AXP2101's gauge found off holds no percent. */
static bool gauge_runs(power_monitor_t *monitor, bool *runs)
{
    uint16_t control = 0x0800;
    bool read = monitor->row != ROW_AXP2101 || i2c_part_read_word(monitor->part, AXP2101_GAUGE_ENABLE, &control);
    *runs = CHIPS[monitor->row].gauge && (control & 0x0800);
    return read;
}

/* The current in less the current out, 0.5 mA a count; the AXP2101 measures none. */
static bool read_current(power_monitor_t *monitor, power_reading_t *reading)
{
    uint16_t charge = 0, discharge = 0;
    if (monitor->row == ROW_AXP2101) {
        return true;
    }
    reading->has_current = i2c_part_read_word(monitor->part, CHARGE_CURRENT, &charge) && i2c_part_read_word(monitor->part, DISCHARGE_CURRENT, &discharge);
    reading->milliamperes = (adc_value(charge, CHIPS[monitor->row].charge_low_bits) - adc_value(discharge, 5)) / 2;
    return reading->has_current;
}

static power_read_t pmic_read(power_monitor_t *monitor, power_reading_t *reading)
{
    uint16_t status, voltage, gauge = 0xFF00;
    bool axp2101 = monitor->row == ROW_AXP2101, runs;
    if (!i2c_part_read_word(monitor->part, STATUS, &status) || !i2c_part_read_word(monitor->part, CHIPS[monitor->row].voltage, &voltage)
        || !gauge_runs(monitor, &runs) || (runs && !i2c_part_read_word(monitor->part, CHIPS[monitor->row].gauge, &gauge))
        || !read_current(monitor, reading)) {
        return POWER_READ_FAILED;
    }
    reading->external = (status & 0x2000) != 0;
    reading->charging = axp2101 ? (status & 0x0060) == 0x0020 : (status & 0x0040) != 0;   /* AXP2101: direction 01 */
    if (status & (axp2101 ? 0x0800 : 0x0020)) {   /* a battery is present; the Tough has none */
        reading->millivolts = (uint16_t) (axp2101 ? voltage & 0x3FFF : adc_value(voltage, 4) * 11 / 10);
    }
    uint8_t percent = (uint8_t) (axp2101 ? gauge >> 8 : (gauge >> 8) & 0x7F);   /* AXP202: bit 7 suspends it, 0x7F before it has one */
    if (runs && percent <= 100) reading->percent = percent;
    return POWER_READ_DONE;
}

const power_chip_t POWER_AXP192 = { BOARD_IO_PART_AXP192, false, 0, pmic_start, pmic_read, NULL };
const power_chip_t POWER_AXP202 = { BOARD_IO_PART_AXP202, false, 0, pmic_start, pmic_read, NULL };
const power_chip_t POWER_AXP2101 = { BOARD_IO_PART_AXP2101, false, 0, pmic_start, pmic_read, NULL };
#endif
