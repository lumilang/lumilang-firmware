/* @req PWR-13. The SY6970, a switching charger of TI's BQ2589x register layout: battery voltage, charge current, charge state and
 * input. Registers from Silergy's AN_SY6970 Rev 0.1. */
#include "power_monitor.h"

#if CONFIG_PANEL_POWER_SY6970
#define CONVERSION_MILLISECONDS 1000   /* Tconv, max 1 s ("Battery Monitor") */
#define POLL_MICROSECONDS 10000        /* how often start asks whether its first conversion is done */

enum { ADC_CONTROL = 0x02, STATUS = 0x0B, IDENTITY = 0x14, BLOCK = 8 };   /* REG0B-REG12 are read as one block */
enum { CONVERSION_START = 0x80, CONVERSION_CONTINUOUS = 0x40 };            /* REG02 */
#define PART_NUMBER 1   /* REG14 bits 5:3; the BQ25896's is 0 */

static bool read_registers(power_monitor_t *monitor, uint8_t first, uint8_t *values, size_t count)
{
    return i2c_part_transfer(monitor->part, &first, 1, values, count);
}

/* CONV_START stays set while a one-shot conversion runs; with CONV_RATE the chip converts every second by itself. */
static bool converting(uint8_t control)
{
    return (control & (CONVERSION_START | CONVERSION_CONTINUOUS)) == CONVERSION_START;
}

/* The next one-shot conversion, REG02's other bits kept: the only write. */
static bool convert(power_monitor_t *monitor, uint8_t control)
{
    return (control & CONVERSION_CONTINUOUS) || i2c_part_write_byte(monitor->part, ADC_CONTROL, control | CONVERSION_START);
}

/* The first conversion is waited for, at most Tconv, so the first read has something to read. */
static bool sy6970_start(power_monitor_t *monitor)
{
    uint8_t identity, control;
    if (!read_registers(monitor, IDENTITY, &identity, 1) || ((identity >> 3) & 7) != PART_NUMBER
        || !read_registers(monitor, ADC_CONTROL, &control, 1) || (!converting(control) && !convert(monitor, control))) {
        return false;
    }
    control |= CONVERSION_START;
    for (int waited = 0; converting(control) && waited < CONVERSION_MILLISECONDS; waited += POLL_MICROSECONDS / 1000) {
        power_monitor_wait(POLL_MICROSECONDS);
        if (!read_registers(monitor, ADC_CONTROL, &control, 1)) break;
    }
    return true;
}

static power_read_t sy6970_read(power_monitor_t *monitor, power_reading_t *reading)
{
    uint8_t control, block[BLOCK];
    if (!read_registers(monitor, ADC_CONTROL, &control, 1)) {
        return POWER_READ_FAILED;
    }
    if (converting(control)) {
        return POWER_READ_LATER;
    }
    if (!read_registers(monitor, STATUS, block, sizeof block) || !convert(monitor, control)) {
        return POWER_READ_FAILED;
    }
    uint8_t charge_state = (block[0] >> 3) & 3;   /* 00 not charging, 01 pre-charge, 10 fast, 11 done */
    reading->charging = charge_state == 1 || charge_state == 2;
    reading->fault = (block[0x0C - STATUS] & 0x38) != 0;   /* CHRG_FAULT input, thermal or safety timer; BAT_FAULT */
    reading->external = (block[0x11 - STATUS] & 0x80) != 0;                             /* BUS_GD */
    reading->millivolts = (uint16_t) (2304 + 20 * (block[0x0E - STATUS] & 0x7F));    /* BATV: 2,304 mV with no cell */
    reading->has_current = reading->external;                                       /* it measures no discharge */
    reading->milliamperes = 50 * (block[0x12 - STATUS] & 0x7F);                      /* ICHGR */
    return POWER_READ_DONE;
}

const power_chip_t POWER_SY6970 = { BOARD_IO_PART_SY6970, true, CONVERSION_MILLISECONDS, sy6970_start, sy6970_read, NULL };
#endif
