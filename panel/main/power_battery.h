#pragma once
/*
 * The cell of a battery panel: one reading at rest through the board's divider, the percent a chemistry's curve gives it,
 * and the floor below which nothing is written or drawn. Pure logic, no IDF: the pins and the clock are passed in, so
 * panel/test/test_power_battery.c asks it with a fake ADC. The curve and the floor are estimates until a meter says otherwise.
 * @req PWR-4 @req HW-132 @req PWR-10
 */
#include <stdbool.h>
#include <stdint.h>

#define POWER_BATTERY_SAMPLES 16
#define POWER_BATTERY_SAMPLES_MIN 12            /* fewer good reads than this and there is no reading */
#define POWER_BATTERY_SETTLE_MS 10              /* the divider's switch is on this long before the first read */
#define POWER_BATTERY_FLOOR_MILLIVOLTS 3400
#define POWER_BATTERY_CELL_MIN_MILLIVOLTS 2500  /* a lithium cell's protection cuts at 2.4-2.8 V: lower is a pin with no cell */
#define POWER_BATTERY_CELL_MAX_MILLIVOLTS 4500  /* 4.2 V charged and a charger's overshoot: higher is no cell either */
#define POWER_BATTERY_SPREAD_MILLIVOLTS 100     /* the middle half of the reads, at the pin: wider is a floating pin (unmeasured) */
#define POWER_BATTERY_FLOOR_SLEEP_SECONDS 86400 /* below the floor the timer wakes once a day, to look again */
#define POWER_BATTERY_UPDATE_MIN_PERCENT 30     /* an update check and a download need this much at rest */
#define POWER_BATTERY_HOLD_MAX_SECONDS 600      /* a tool's HOLD on a battery panel, unless forced */

typedef enum { POWER_CHEMISTRY_LIPO, POWER_CHEMISTRY_COUNT } power_chemistry_t;

/* The setup line's `batt=`: a pin of -1 is not wired; no adc means no battery. The divider is in hundredths (2.0 is 200). */
typedef struct {
    int adc;
    int divider_hundredths;
    int enable;
    int chemistry;
} power_battery_pins_t;

typedef struct {
    void *context;
    void (*enable)(void *context, int pin, bool on);
    void (*wait_ms)(void *context, uint32_t milliseconds);
    bool (*read_millivolts)(void *context, int adc, uint32_t *millivolts);   /* calibrated, at the pin */
} power_battery_io_t;

/* An ADC pin, a divider and a chemistry this build knows. */
bool power_battery_declared(const power_battery_pins_t *pins);
/* One cell's voltage a cell can give. */
bool power_battery_is_cell(uint32_t cell_millivolts);
/* Switch on, settle, take POWER_BATTERY_SAMPLES reads, switch off; the median times the divider. False when the board
 * declares no battery, too few reads were good, the reads drift or the median is no cell's voltage. The switch is off
 * again on every path. */
bool power_battery_sample(const power_battery_pins_t *pins, const power_battery_io_t *io, uint16_t *millivolts);
/* 0-100 from the chemistry's table, interpolated: never falls as the voltage rises. */
uint8_t power_battery_percent(int chemistry, uint16_t millivolts);
bool power_battery_below_floor(uint16_t millivolts);
bool power_battery_allows_update(uint8_t percent);
/* The seconds a HOLD of `requested` is granted: all of it with no battery, none below the update minimum, else capped. */
uint32_t power_battery_hold_seconds(bool has_battery, uint8_t percent, uint32_t requested, bool forced);

/* The same on the chip's ADC (power_battery_esp.c): the calibrated reads of the pin, nothing when the chip has no calibration. */
bool power_battery_read(const power_battery_pins_t *pins, uint16_t *millivolts);
