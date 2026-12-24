/* @req PWR-11 @req PWR-15. The fuel gauges, which give the pack's voltage and their own state of charge. BQ27220: TI SLUUBD4A;
 * BQ27427: TI SLUUCD5B (sections named). MAX17048: Maxim 19-6171 Rev 7 (table 2). */
#include "power_monitor.h"

#define READ_GAP_MILLISECONDS 500   /* TI: commands at most twice a second, or its watchdog may reset it (SLUUBD4A 5.3, SLUUCD5B 3.3) */

#if CONFIG_PANEL_POWER_TI_GAUGE
#define PACKET_GAP_MICROSECONDS 66   /* t(BUF) after every packet at 400 kHz (SLUUBD4A 5.3, SLUUCD5B 3.3) */
enum { CONTROL = 0x00, DEVICE_NUMBER = 0x0001, MILLIVOLTS_MAX = 6000 };   /* SLUUBD4A 2.2, 2.2.2, 2.6; SLUUCD5B 5.1, 5.1.2, 5.3 */

/* What differs: the type, the command it is answered on, Voltage() and StateOfCharge(). */
static const struct {
    uint8_t chip, answer, voltage, state_of_charge;
    uint16_t type;
} GAUGES[] = {
    { BOARD_IO_PART_BQ27220, 0x40, 0x08, 0x2C, 0x0220 },   /* on MACData() (SLUUBD4A 2.29, 2.6, 2.21, 2.2.2) */
    { BOARD_IO_PART_BQ27427, 0x00, 0x04, 0x1C, 0x0427 },   /* on Control() itself (SLUUCD5B 5.1.2, 5.3, 5.11) */
};

static bool gauge_word(power_monitor_t *monitor, uint8_t command, uint16_t *value)
{
    bool read = i2c_part_read_word(monitor->part, command, value);
    power_monitor_wait(PACKET_GAP_MICROSECONDS);
    return read;
}

/* One byte a packet: above 100 kHz the gauges take no more. */
static bool gauge_byte(power_monitor_t *monitor, uint8_t command, uint8_t value)
{
    bool written = i2c_part_write_byte(monitor->part, command, value);
    power_monitor_wait(PACKET_GAP_MICROSECONDS);
    return written;
}

/* The gauge names itself after the DEVICE_NUMBER subcommand, the only thing written to it. */
static bool gauge_start(power_monitor_t *monitor)
{
    uint16_t type = 0;
    monitor->row = GAUGES[0].chip != monitor->chip->chip;
    return gauge_byte(monitor, CONTROL, DEVICE_NUMBER & 0xFF) && gauge_byte(monitor, CONTROL + 1, DEVICE_NUMBER >> 8)
        && gauge_word(monitor, GAUGES[monitor->row].answer, &type) && type == GAUGES[monitor->row].type;
}

static power_read_t gauge_read(power_monitor_t *monitor, power_reading_t *reading)
{
    uint16_t percent = 0;
    bool read = gauge_word(monitor, GAUGES[monitor->row].voltage, &reading->millivolts) && reading->millivolts <= MILLIVOLTS_MAX
             && gauge_word(monitor, GAUGES[monitor->row].state_of_charge, &percent) && percent <= 100;
    reading->percent = (uint8_t) percent;
    return read ? POWER_READ_DONE : POWER_READ_FAILED;
}

const power_chip_t POWER_BQ27220 = { BOARD_IO_PART_BQ27220, true, READ_GAP_MILLISECONDS, gauge_start, gauge_read, NULL };
const power_chip_t POWER_BQ27427 = { BOARD_IO_PART_BQ27427, true, READ_GAP_MILLISECONDS, gauge_start, gauge_read, NULL };
#endif

#if CONFIG_PANEL_POWER_MAX17048
enum { VCELL = 0x02, SOC = 0x04, VERSION = 0x08 };

/* VERSION is 0x001_, the production version in the low nibble. */
static bool max17048_start(power_monitor_t *monitor)
{
    uint16_t version = 0;
    return i2c_part_read_word(monitor->part, VERSION, &version) && (version & 0xFFF0) == 0x0010;
}

/* 78.125 uV a count is 5/64 mV; SOC is 1/256 %, and the default model's may pass 100 near full. */
static power_read_t max17048_read(power_monitor_t *monitor, power_reading_t *reading)
{
    uint16_t voltage = 0, charge = 0;
    if (!i2c_part_read_word(monitor->part, VCELL, &voltage) || !i2c_part_read_word(monitor->part, SOC, &charge)) {
        return POWER_READ_FAILED;
    }
    reading->millivolts = (uint16_t) (voltage * 5u >> 6);
    reading->percent = (uint8_t) (charge >> 8 > 100 ? 100 : charge >> 8);
    return POWER_READ_DONE;
}

const power_chip_t POWER_MAX17048 = { BOARD_IO_PART_MAX17048, false, READ_GAP_MILLISECONDS, max17048_start, max17048_read, NULL };
#endif
