#pragma once
/*
 * The chips that read a board's pack: one reading, one place that keeps, drops and reports it, and per chip only its registers
 * (power_ina226.c, power_gauge.c, power_pmic.c, power_charger.c). Pure logic, no IDF: a chip is reached through i2c_part.h's
 * calls and power_monitor_wait(), which the host tests answer with a fake chip. The reading is reported only; the floor, the
 * update refusal and the HOLD cap stay with the divider (power_sleep.c).
 * @req PWR-8 @req HW-172 @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15
 */
#include <stdbool.h>
#include <stdint.h>

#include "i2c_part.h"
#include "power_report.h"

/* The switches of the chips a board declares (Kconfig.projbuild); the host tests read every one. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#else
#define CONFIG_PANEL_POWER_INA226 1
#define CONFIG_PANEL_POWER_TI_GAUGE 1
#define CONFIG_PANEL_POWER_MAX17048 1
#define CONFIG_PANEL_POWER_PMIC 1
#define CONFIG_PANEL_POWER_SY6970 1
#endif

#define POWER_MONITOR_FAILURES_MAX 2       /* failed reads in a row that drop the reading */
#define POWER_MONITOR_PERCENT_NONE 0xFF    /* the chip has no gauge: the cell curve at the voltage */

/* What a chip read of the pack; charging, external and fault are 1, 0, or -1 where the chip cannot tell. */
typedef struct {
    uint16_t millivolts;   /* the pack's; 0 when the chip sees no cell */
    uint8_t cells;         /* in series */
    uint8_t percent;       /* the chip's own, or POWER_MONITOR_PERCENT_NONE */
    int8_t charging;
    int8_t external;       /* power on the board's input */
    int8_t fault;          /* the charger reports one */
    bool has_current;
    int32_t milliamperes;  /* charging positive */
} power_reading_t;

typedef enum { POWER_READ_FAILED, POWER_READ_DONE, POWER_READ_LATER } power_read_t;   /* LATER: a conversion still runs */

typedef struct power_chip power_chip_t;

/* An opened chip and its last reading. */
typedef struct {
    void *part;                   /* i2c_part.h's calls take it */
    const board_io_part_t *entry;   /* the line's */
    const power_chip_t *chip;
    uint8_t row;                  /* a chip file's own: which of its rows answered */
    uint8_t failures;
    bool asked, has_reading;
    uint32_t asked_milliseconds;
    power_reading_t reading;
} power_monitor_t;

struct power_chip {
    uint8_t chip;                 /* board_io_part_chip_t */
    bool low_byte_first;
    uint16_t gap_milliseconds;    /* between two reads; a sooner one keeps the last reading */
    bool (*start)(power_monitor_t *monitor);   /* false for a chip that does not answer as itself */
    power_read_t (*read)(power_monitor_t *monitor, power_reading_t *reading);   /* `reading` starts as one cell with nothing known */
    bool (*power_down)(power_monitor_t *monitor);   /* before a deep sleep; NULL for a chip that rests by itself */
};

extern const power_chip_t POWER_INA226;
extern const power_chip_t POWER_BQ27220, POWER_BQ27427, POWER_MAX17048;
extern const power_chip_t POWER_AXP192, POWER_AXP202, POWER_AXP2101;   /* one reader: the identity register picks the row */
extern const power_chip_t POWER_SY6970;

/* One read of the chip; false while there is no reading: before the first good one, and after POWER_MONITOR_FAILURES_MAX
 * failed reads in a row (one keeps the last). */
bool power_monitor_sample(power_monitor_t *monitor, uint32_t now_milliseconds);
/* The reading as up/power's battery fields; the cell's only at a cell's voltage, a charger's facts with any reading. Nothing without one. */
void power_monitor_report(const power_monitor_t *monitor, power_report_t *report);
/* At least this long; power_monitor_esp.c's. */
void power_monitor_wait(uint32_t microseconds);

/* The same on the chip (power_monitor_esp.c): the one of a `part=` value this image reads, opened on its bus, read into
 * `report`, and powered down before a deep sleep. */
#if !defined(ESP_PLATFORM) || PANEL_SIM || CONFIG_PANEL_POWER_MONITOR
bool power_monitor_open(const char *parts, int touch_sda, int touch_scl);
bool power_monitor_read(power_report_t *report);
bool power_monitor_close(void);
#else   /* no board of the image has one */
static inline bool power_monitor_open(const char *parts, int touch_sda, int touch_scl)
{
    (void) parts;
    (void) touch_sda;
    (void) touch_scl;
    return false;
}
static inline bool power_monitor_read(power_report_t *report) { (void) report; return false; }
static inline bool power_monitor_close(void) { return true; }
#endif
