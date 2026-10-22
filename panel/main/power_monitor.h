#pragma once
/*
 * The INA226 on a board's pack (PWR-8): the bus and shunt-voltage registers, read over an I2C callback, as the pack's
 * millivolts and a signed current, charging positive. Pure logic, no IDF, as power_battery.h: panel/test/test_power_monitor.c
 * asks it with a fake chip. Only the configuration register's MODE bits are written: continuous at start, power-down
 * before a deep sleep. The reading is reported only; the floor, the update refusal and the HOLD cap stay with the
 * divider (power_sleep.c). Sections are TI SBOS547C's.
 * @req PWR-8 @req HW-172
 */
#include <stdbool.h>
#include <stdint.h>

#include "board_io_part.h"
#include "power_report.h"

#define POWER_MONITOR_FAILURES_MAX 2          /* failed reads in a row that drop the reading */
#define POWER_MONITOR_REGISTER_CONFIGURATION 0x00   /* AVG 11..9, VBUSCT 8..6, VSHCT 5..3, MODE 2..0 (7.1.1) */
#define POWER_MONITOR_REGISTER_SHUNT 0x01     /* signed, 2.5 uV a count (7.1.2) */
#define POWER_MONITOR_REGISTER_BUS 0x02       /* bits 14..0, 1.25 mV a count (7.1.3) */
#define POWER_MONITOR_REGISTER_MANUFACTURER 0xFE     /* TI's id, reads POWER_MONITOR_MANUFACTURER_ID (7.1.9) */
#define POWER_MONITOR_MANUFACTURER_ID 0x5449
#define POWER_MONITOR_CONFIGURATION_RESET 0x4127    /* the reset value: 1 average, 1.1 ms each, continuous (7.1.1) */
#define POWER_MONITOR_MODE_MASK 0x0007
#define POWER_MONITOR_MODE_CONTINUOUS 0x0007  /* shunt and bus, continuous (table 7-6) */
#define POWER_MONITOR_MODE_POWER_DOWN 0x0000  /* 0.5 uA typical against 330 uA converting (5.5) */
#define POWER_MONITOR_RECOVERY_MICROSECONDS 40   /* out of power-down (6.3.1) */

typedef struct {
    void *context;
    bool (*read_register)(void *context, uint8_t register_index, uint16_t *value);   /* the big-endian word, false on a bus error */
    bool (*write_register)(void *context, uint8_t register_index, uint16_t value);
    void (*wait_microseconds)(void *context, uint32_t microseconds);   /* at least this long */
} power_monitor_io_t;

typedef struct {
    board_io_part_t part;
    bool started;
    uint8_t failures;
    bool has_reading;
    uint16_t millivolts;   /* the pack's */
    int32_t milliamperes;     /* charging positive; only when the orientation is known */
} power_monitor_t;

/* The INA226 of `part`, started once it answers TI's manufacturer id and converts continuously; false and not started
 * for another answer or none. A part found in another mode, a sleep's power-down among them, is set to continuous and
 * waited on for one conversion: until then it still holds the values from before. */
bool power_monitor_start(power_monitor_t *monitor, const board_io_part_t *part, const power_monitor_io_t *io);
/* One read of both registers; false while there is no reading: before the first good read, and after
 * POWER_MONITOR_FAILURES_MAX failed reads in a row (one keeps the last). */
bool power_monitor_sample(power_monitor_t *monitor, const power_monitor_io_t *io);
/* The part's MODE set to power-down, its other bits kept (the reset value's when they cannot be read); the monitor
 * stops. False when the write failed. */
bool power_monitor_power_down(power_monitor_t *monitor, const power_monitor_io_t *io);
/* One averaged shunt and bus conversion under `configuration`, plus the recovery from power-down. */
uint32_t power_monitor_conversion_microseconds(uint16_t configuration);
uint16_t power_monitor_bus_millivolts(uint16_t raw);
/* The current through a shunt of `shunt_resistance` micro-ohms for a raw shunt-voltage count, rounded half away from zero. */
int32_t power_monitor_shunt_milliamperes(int16_t raw, int32_t shunt_resistance);
/* The pack's battery fields of `report` (mv, pct at one cell's voltage, ma when the orientation is known); none without a reading. */
void power_monitor_report(const power_monitor_t *monitor, power_report_t *report);

/* The same on the chip (power_monitor_esp.c): the INA226 of a `part=` value opened on the touch pair, read into
 * `report`, and powered down before a deep sleep. */
bool power_monitor_open(const char *parts, int touch_sda, int touch_scl);
bool power_monitor_read(power_report_t *report);
bool power_monitor_close(void);
