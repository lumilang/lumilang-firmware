#pragma once
/* The INA226 a `part=` entry names: the pack behind a shunt, its voltage and current. Only the configuration register's MODE
 * bits are written: continuous at start, power-down before a deep sleep. Sections are TI SBOS547C's. @req PWR-8 @req HW-172 */
#include <stdint.h>

#define POWER_INA226_REGISTER_CONFIGURATION 0x00   /* AVG 11..9, VBUSCT 8..6, VSHCT 5..3, MODE 2..0 (7.1.1) */
#define POWER_INA226_REGISTER_SHUNT 0x01           /* signed, 2.5 uV a count (7.1.2) */
#define POWER_INA226_REGISTER_BUS 0x02             /* bits 14..0, 1.25 mV a count (7.1.3) */
#define POWER_INA226_REGISTER_MANUFACTURER 0xFE
#define POWER_INA226_MANUFACTURER_ID 0x5449        /* 7.1.9 */
#define POWER_INA226_CONFIGURATION_RESET 0x4127    /* 1 average, 1.1 ms bus, 1.1 ms shunt, continuous (7.1.1) */
#define POWER_INA226_MODE_MASK 0x0007
#define POWER_INA226_MODE_CONTINUOUS 0x0007        /* shunt and bus (table 7-6) */
#define POWER_INA226_MODE_POWER_DOWN 0x0000        /* 0.5 uA typical against 330 uA converting (5.5) */
#define POWER_INA226_RECOVERY_MICROSECONDS 40      /* out of power-down (6.3.1) */

/* One averaged shunt and bus conversion under `configuration`, plus the recovery from power-down. */
uint32_t power_ina226_conversion_microseconds(uint16_t configuration);
uint16_t power_ina226_bus_millivolts(uint16_t raw);
/* The current through a shunt of `shunt_resistance` micro-ohms for a raw shunt-voltage count, rounded half away from zero. */
int32_t power_ina226_shunt_milliamperes(int16_t raw, int32_t shunt_resistance);
