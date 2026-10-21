#pragma once
/*
 * The INA226 on a board's pack (PWR-8): the bus and shunt-voltage registers, read over an I2C callback, as the pack's
 * millivolts and a signed current, charging positive. Pure logic, no IDF, as power_battery.h: panel/test/test_power_monitor.c
 * asks it with a fake chip. No register of the part is written. The reading is reported only; the floor, the update
 * refusal and the HOLD cap stay with the divider (power_sleep.c).
 * @req PWR-8 @req HW-172
 */
#include <stdbool.h>
#include <stdint.h>

#include "board_io_part.h"
#include "power_report.h"

#define POWER_MONITOR_FAILURES_MAX 2          /* failed reads in a row that drop the reading */
#define POWER_MONITOR_REGISTER_SHUNT 0x01     /* signed, 2.5 uV a count (TI SBOS547, 7.6.2) */
#define POWER_MONITOR_REGISTER_BUS 0x02       /* bits 14..0, 1.25 mV a count (7.6.3) */
#define POWER_MONITOR_REGISTER_MANUFACTURER 0xFE     /* TI's id, reads POWER_MONITOR_MANUFACTURER_ID (7.6.8) */
#define POWER_MONITOR_MANUFACTURER_ID 0x5449

typedef struct {
    void *context;
    bool (*read_register)(void *context, uint8_t register_index, uint16_t *value);   /* the big-endian word, false on a bus error */
} power_monitor_io_t;

typedef struct {
    board_io_part_t part;
    bool started;
    uint8_t failures;
    bool has_reading;
    uint16_t millivolts;   /* the pack's */
    int32_t milliamperes;     /* charging positive; only when the orientation is known */
} power_monitor_t;

/* The INA226 of `part`, started once it answers TI's manufacturer id; false and not started for another answer or none. */
bool power_monitor_start(power_monitor_t *monitor, const board_io_part_t *part, const power_monitor_io_t *io);
/* One read of both registers; false while there is no reading: before the first good read, and after
 * POWER_MONITOR_FAILURES_MAX failed reads in a row (one keeps the last). */
bool power_monitor_sample(power_monitor_t *monitor, const power_monitor_io_t *io);
uint16_t power_monitor_bus_millivolts(uint16_t raw);
/* The current through a shunt of `shunt_resistance` micro-ohms for a raw shunt-voltage count, rounded half away from zero. */
int32_t power_monitor_shunt_milliamperes(int16_t raw, int32_t shunt_resistance);
/* The pack's battery fields of `report` (mv, pct at one cell's voltage, ma when the orientation is known); none without a reading. */
void power_monitor_report(const power_monitor_t *monitor, power_report_t *report);

/* The same on the chip (power_monitor_esp.c): the INA226 of a `part=` value opened on the touch pair, then read into `report`. */
bool power_monitor_open(const char *parts, int touch_sda, int touch_scl);
bool power_monitor_read(power_report_t *report);
