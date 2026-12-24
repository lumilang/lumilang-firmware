/* @req PWR-11 @req PWR-12 @req PWR-13 @req PWR-15. The battery and charger chips beside the INA226, each over a fake chip of byte
 * registers, from the start to up/power's batt. Register values are worked out by hand from the datasheets, never from the code
 * under test: BQ27220 TI SLUUBD4A, BQ27427 TI SLUUCD5B, MAX17048 Maxim 19-6171 table 2, AXP192 and AXP202 9.4 and 9.7, AXP2101 and TG28 6.13.2, SY6970
 * Silergy AN_SY6970 Rev 0.1.
 *
 *     cc -Wall -Wextra -Werror -o test_power_chips test_power_chips.c ../main/power_gauge.c ../main/power_pmic.c ../main/power_charger.c \
 *        ../main/power_monitor.c ../main/power_battery.c ../main/power_report.c ../main/power_state.c \
 *        -I../main -I../../components/board_io/include
 */
#include "power_chip_fake.h"

/* ---- The gauges ---- */

/* A TI gauge's command codes: where DEVICE_NUMBER (0x0001 written to Control()) answers, Voltage(), StateOfCharge(). */
typedef struct {
    const power_chip_t *driver;
    uint16_t type;
    uint8_t answer, voltage, charge;
    const char *start_log;
} model_t;
static const model_t BQ27220 = { &POWER_BQ27220, 0x0220, 0x40, 0x08, 0x2C, "w00=01 w01=00 r40+2 r08+2 r2c+2 " };   /* SLUUBD4A 2.2.2, 2.6, 2.21 */
static const model_t BQ27427 = { &POWER_BQ27427, 0x0427, 0x00, 0x04, 0x1C, "w00=01 w01=00 r00+2 r04+2 r1c+2 " };   /* SLUUCD5B 5.1.2, 5.3, 5.11 */

static uint16_t s_device_type;
static uint8_t s_answer;
static void gauge_written(chip_t *chip, uint8_t index, uint8_t value)
{
    (void) value;
    if (index == 0x01 && chip->registers[0] == 0x01 && chip->registers[1] == 0x00) put_word(chip, s_answer, s_device_type);
}

/* 3912 mV, 64 %. */
static chip_t a_gauge(const model_t *model)
{
    chip_t chip = { .low_byte_first = true, .written = gauge_written };
    s_device_type = model->type;
    s_answer = model->answer;
    put_word(&chip, model->voltage, 3912);
    put_word(&chip, model->charge, 64);
    return chip;
}

static void ti_gauge(const model_t *model, const model_t *other)
{
    chip_t chip = a_gauge(model);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, model->driver, NULL), "a TI gauge starts");
    ok(power_monitor_sample(&monitor, 1000) && !strcmp(chip.log, model->start_log),
       "DEVICE_NUMBER in two one-byte writes, its answer, then Voltage and StateOfCharge");
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":3912,\"pct\":64}"), "its voltage and its own charge, not the curve's");
    ok(power_monitor_sample(&monitor, 1499) && chip.packets == 5, "within 500 ms of the last read the gauge is not spoken to");
    put_word(&chip, model->voltage, 6001);
    power_monitor_sample(&monitor, 1500);
    ok(!power_monitor_sample(&monitor, 2000) && !strcmp(battery_of(&monitor), ""), "a voltage over 6000 mV counts as a failed read");
    put_word(&chip, model->voltage, 3700);
    put_word(&chip, model->charge, 101);
    ok(!power_monitor_sample(&monitor, 2500), "a charge over 100 % too");
    put_word(&chip, model->charge, 100);
    ok(power_monitor_sample(&monitor, 3000) && monitor.reading.percent == 100, "the range's end is kept");
    ok(chip.short_gaps == 0, "66 us between every two packets throughout");

    chip = a_gauge(model);
    s_device_type = 0x0421;
    ok(!opened(&monitor, &chip, model->driver, NULL), "another device type is not started");
    chip = a_gauge(model);
    chip.failing = 1;
    ok(!opened(&monitor, &chip, model->driver, NULL), "no answer, no start");
    chip = a_gauge(other);
    ok(!opened(&monitor, &chip, model->driver, NULL), "the other TI gauge under its name does not start");
}

/* 3.9125 V is 50,080 steps of 78.125 uV; 64.5 % is 64 * 256 + 128 steps of 1/256 %. */
static chip_t a_max17048(uint16_t version)
{
    chip_t chip = { .low_byte_first = false };
    put_word(&chip, 0x08, version);
    put_word(&chip, 0x02, 50080);
    put_word(&chip, 0x04, 64 * 256 + 128);
    return chip;
}

static void max17048(void)
{
    chip_t chip = a_max17048(0x0012);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_MAX17048, NULL) && power_monitor_sample(&monitor, 0) && !strcmp(chip.log, "r08+2 r02+2 r04+2 "),
       "a MAX17048: VERSION, then VCELL and SOC, and nothing written");
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":3912,\"pct\":64}"), "VCELL at 78.125 uV a step and SOC's whole percent");
    put_word(&chip, 0x02, 65535);
    put_word(&chip, 0x04, 103 * 256);
    ok(power_monitor_sample(&monitor, 500) && monitor.reading.millivolts == 5119 && monitor.reading.percent == 100,
       "the top of VCELL, and a SOC above 100 % near full reads as 100");
    static const uint16_t OTHERS[] = { 0x0000, 0x0020, 0x0110, 0xFFFF, 0x0220 };
    for (size_t other = 0; other < sizeof OTHERS / sizeof OTHERS[0]; other++) {
        chip = a_max17048(OTHERS[other]);
        ok(!opened(&monitor, &chip, &POWER_MAX17048, NULL) && chip.reads == 1, "another chip at 0x36 is not read as a gauge");
    }
    chip = a_max17048(0x001F);
    ok(opened(&monitor, &chip, &POWER_MAX17048, NULL), "every production version in the low nibble starts");
}

/* ---- The PMICs ---- */

/* The ADC's high 8 bits and low `low_bits` of a count, as 78H-7DH hold it. */
static void put_count(chip_t *chip, uint8_t index, unsigned count, int low_bits)
{
    chip->registers[index] = (uint8_t) (count >> low_bits);
    chip->registers[index + 1] = (uint8_t) (count & ((1u << low_bits) - 1));
}

/* A charging cell on USB: 3,850 mV is 3500 counts of 1.1 mV, 300 mA in is 600 counts of 0.5 mA, none out; 7BH holds the
 * charge current's low 5 bits on the AXP192 and 4 on the AXP202. */
static chip_t an_axp(uint8_t identity)
{
    chip_t chip = { .low_byte_first = false };
    chip.registers[0x03] = identity;
    chip.registers[0x00] = 0x20 | 0x04;   /* VBUS present, current into the cell */
    chip.registers[0x01] = 0x40 | 0x20;   /* charging, battery present */
    chip.registers[0x82] = 0x83;          /* the power-on value: battery voltage, APS, TS */
    chip.registers[0xB9] = 0x80 | 57;     /* bit 7 is the gauge's suspend bit, not the percent */
    put_count(&chip, 0x78, 3500, 4);
    put_count(&chip, 0x7A, 600, identity == 0x41 ? 4 : 5);
    return chip;
}

static void axp192(void)
{
    chip_t chip = an_axp(0x03);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_AXP192, NULL) && strstr(chip.log, "w82=c3 ") && chip.writes == 1 && chip.waited >= 40000,
       "the battery current's ADC is switched on, the other enables kept, and one 25 Hz sample waited out");
    ok(power_monitor_sample(&monitor, 0) && !strcmp(battery_of(&monitor), "\"batt\":{\"mv\":3850,\"pct\":45,\"ma\":300,\"chg\":true,\"ext\":true}"),
       "an AXP192 charging on USB, its percent from the curve, 3,850 mV between 30 % at 3,790 and 50 % at 3,870");
    put_count(&chip, 0x7A, 0, 5);
    put_count(&chip, 0x7C, 8191, 5);   /* the 13-bit maximum */
    put_count(&chip, 0x78, 4000, 4);
    chip.registers[0x00] = 0x00;
    chip.registers[0x01] = 0x20;
    ok(power_monitor_sample(&monitor, 1) && monitor.reading.milliamperes == -4095 && monitor.reading.millivolts == 4400
           && strstr(battery_of(&monitor), "\"chg\":false,\"ext\":false}"), "a draining cell off USB: 8191 counts out are -4095 mA");
    ok(chip.writes == 1, "a sample writes nothing");

    chip = an_axp(0x03);
    chip.registers[0x82] = 0xFF;
    chip.registers[0x01] = 0x00;
    ok(opened(&monitor, &chip, &POWER_AXP192, NULL) && !chip.writes && !chip.waited, "an ADC already on is not written and not waited on");
    power_monitor_sample(&monitor, 0);
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"ext\":true}"), "a board with no cell, the Tough, says only that power is in");
}

static void axp202(void)
{
    chip_t chip = an_axp(0x41);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_AXP192, NULL) && power_monitor_sample(&monitor, 0) && monitor.reading.percent == 57,
       "an AXP202 under the AXP192's name is read as itself: its gauge gives the percent, the suspend bit masked");
    ok(monitor.reading.milliamperes == 300, "its charge current is 12 bits: 600 counts in are +300 mA");
    put_count(&chip, 0x7A, 4095, 4);
    ok(power_monitor_sample(&monitor, 1) && monitor.reading.milliamperes == 2047, "4095 counts in are +2047 mA, not twice that");
    chip.registers[0xB9] = 0x7F;
    ok(power_monitor_sample(&monitor, 2) && monitor.reading.percent == POWER_MONITOR_PERCENT_NONE, "0x7F, before the gauge has a value, is no percent");
    chip.registers[0xB9] = 101;
    ok(power_monitor_sample(&monitor, 3) && monitor.reading.percent == POWER_MONITOR_PERCENT_NONE, "a percent over 100 is none");
}

/* An AXP2101 or TG28 charging a 3,850 mV cell on USB at 57 %: 3850 counts of 1 mV in 34H/35H, VBUS good and a battery in 00H, 01H
 * bits 6:5 01 and constant current (010) in bits 2:0, the battery ADC and gauge at power-on. */
static chip_t an_axp2101(void)
{
    chip_t chip = { .low_byte_first = false };
    chip.registers[0x03] = 0x4A;
    chip.registers[0x00] = 0x20 | 0x08 | 0x10;
    chip.registers[0x01] = 0x20 | 0x10 | 0x02;
    chip.registers[0x18] = 0x08 | 0x02;          /* gauge and cell charging on */
    chip.registers[0x30] = 0x03;                 /* battery voltage and TS ADCs */
    chip.registers[0x34] = 0xC0 | (3850 >> 8);   /* bits 7:6 are the ADC debug channel, not the voltage */
    chip.registers[0x35] = 3850 & 0xFF;
    chip.registers[0xA4] = 57;
    chip.registers[0x78] = 0xFF;                 /* the AXP192's voltage register, which this chip must not be read at */
    return chip;
}

static void axp2101(void)
{
    chip_t chip = an_axp2101();
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_AXP2101, NULL) && power_monitor_sample(&monitor, 0) && !chip.writes, "an AXP2101 with its ADC on writes nothing");
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":3850,\"pct\":57,\"chg\":true,\"ext\":true}"),
       "3850 counts of 1 mV, A4H the percent, battery, charge and VBUS from 00H and 01H; no current measured, so no ma");
    chip.registers[0x00] = 0x08;          /* off USB */
    chip.registers[0x01] = 0x40 | 0x05;   /* discharging, not charging */
    chip.registers[0xA4] = 101;
    ok(power_monitor_sample(&monitor, 1) && !monitor.reading.external && !monitor.reading.charging && monitor.reading.percent == POWER_MONITOR_PERCENT_NONE,
       "a draining cell off USB; a percent over 100 is none");
    chip.registers[0x01] = 0x60;   /* the reserved direction 11 */
    ok(power_monitor_sample(&monitor, 2) && !monitor.reading.charging, "only direction 01 is charging");

    chip = an_axp2101();
    chip.registers[0x30] = 0x02;   /* battery voltage ADC off */
    ok(opened(&monitor, &chip, &POWER_AXP2101, NULL) && strstr(chip.log, "w30=03 ") && chip.writes == 1 && !chip.waited,
       "the battery voltage ADC is switched on, TS kept; the datasheet states no rate, so nothing is waited");
    chip.registers[0x18] = 0x02;   /* gauge off */
    ok(power_monitor_sample(&monitor, 0) && monitor.reading.percent == POWER_MONITOR_PERCENT_NONE && chip.writes == 1, "a stopped gauge's A4H is no percent");
}

static void pmic_identity(void)
{
    int wrong = 0;
    for (unsigned identity = 0; identity < 256; identity++) {
        chip_t chip = an_axp((uint8_t) identity);
        power_monitor_t monitor;
        bool known = identity == 0x03 || identity == 0x41 || identity == 0x4A;
        wrong += opened(&monitor, &chip, &POWER_AXP202, NULL) != known || (!known && chip.writes);
    }
    ok(!wrong, "only 0x03, 0x41 and 0x4A start a reading; another writes nothing");
}

/* ---- The charger ---- */

static uint32_t s_conversion_microseconds, s_conversion_ends;

/* CONV_START is set until the conversion is done ("Battery Monitor"). */
static void sy6970_settle(chip_t *chip)
{
    if (!(chip->registers[0x02] & 0x40) && chip->waited >= s_conversion_ends) chip->registers[0x02] &= 0x7F;
}

static void sy6970_written(chip_t *chip, uint8_t index, uint8_t value)
{
    if (index == 0x02 && (value & 0x80)) s_conversion_ends = chip->waited + s_conversion_microseconds;
}

/* An SY6970 (REG14 PN 001, DEV_REV 01), fast charging from USB: BATV 0x50 (3,904 mV), BUS_GD with 5.0 V, ICHGR 0x0A (500 mA). */
static chip_t an_sy6970(uint32_t conversion_microseconds)
{
    chip_t chip = { .low_byte_first = true, .settle = sy6970_settle, .written = sy6970_written };
    s_conversion_microseconds = conversion_microseconds;
    s_conversion_ends = 0;
    chip.registers[0x02] = 0x31;   /* REG02's POR bits besides CONV_START: kept by the write */
    chip.registers[0x0B] = 0x14;   /* CHRG_STAT (bits 4:3) 10 fast charging, PG_STAT (bit 2) */
    chip.registers[0x0E] = 0x50;
    chip.registers[0x11] = 0x80 | 24;
    chip.registers[0x12] = 0x0A;
    chip.registers[0x14] = 0x09;
    return chip;
}

static void sy6970_start(void)
{
    chip_t chip = an_sy6970(25000);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_SY6970, NULL) && !strcmp(chip.log, "r14+1 r02+1 w02=b1 r02+1 r02+1 r02+1 ") && chip.waited == 30000,
       "PN, REG02, CONV_START with REG02's other bits kept, 10 ms polls until it clears");
    ok(power_monitor_sample(&monitor, 1000) && !strcmp(battery_of(&monitor),
       "\"batt\":{\"mv\":3904,\"pct\":56,\"ma\":500,\"chg\":true,\"ext\":true,\"fault\":false}"), "BATV 2.304 V + 80 x 20 mV, ICHGR 10 x 50 mA");
    int packets = chip.packets;
    ok(power_monitor_sample(&monitor, 1999) && chip.packets == packets, "within Tconv of the last read nothing is asked");

    chip = an_sy6970(25000);
    chip.registers[0x14] = 0x01;   /* PN 000: a BQ25896 */
    ok(!opened(&monitor, &chip, &POWER_SY6970, NULL) && chip.writes == 0, "another PN is not started and not written");
    chip = an_sy6970(25000);
    chip.registers[0x02] |= 0x40;   /* CONV_RATE: the chip converts every second by itself */
    ok(opened(&monitor, &chip, &POWER_SY6970, NULL) && power_monitor_sample(&monitor, 0) && chip.writes == 0 && chip.waited == 0,
       "a chip converting continuously is read at once, and never written");
    chip = an_sy6970(5000000);   /* a conversion held by input detection */
    ok(opened(&monitor, &chip, &POWER_SY6970, NULL) && chip.waited == 1000000, "the first conversion is waited for at most Tconv, 1 s");
    ok(!power_monitor_sample(&monitor, 1000) && !strstr(chip.log, "r0b"), "one still running gives no reading, its registers unread");
    chip.waited = 6000000;
    ok(power_monitor_sample(&monitor, 1001) && monitor.reading.millivolts == 3904, "once it ends, the next sample reads it");
}

static void sy6970_reading(void)
{
    chip_t chip = an_sy6970(0);
    power_monitor_t monitor;
    opened(&monitor, &chip, &POWER_SY6970, NULL);
    chip.registers[0x0B] = 0x18;      /* CHRG_STAT 11 done */
    chip.registers[0x0E] = 0x7F;      /* 4,844 mV, BATV's top */
    chip.registers[0x11] = 0x00;      /* no bus */
    chip.registers[0x12] = 0x7F;      /* 6,350 mA, ICHGR's top */
    ok(power_monitor_sample(&monitor, 0) && monitor.reading.millivolts == 4844 && monitor.reading.milliamperes == 6350 && !monitor.reading.charging
           && !monitor.reading.external && !monitor.reading.has_current, "the ranges' tops, a finished charge and no bus: it measures no discharge");
    chip.registers[0x0B] = 0x08;      /* CHRG_STAT 01 pre-charge */
    chip.registers[0x0E] = 0x80;      /* THERM_STAT only: BATV 0 */
    chip.registers[0x11] = 0x80;
    ok(power_monitor_sample(&monitor, 1000) && monitor.reading.charging && monitor.reading.millivolts == 2304
           && !strcmp(battery_of(&monitor), "\"batt\":{\"ext\":true,\"fault\":false}"), "BATV's floor with no cell is no battery; the charger still says so");
    static const uint8_t FAULTS[] = { 0x10, 0x20, 0x30, 0x08 }, OTHERS[] = { 0x80, 0x40, 0x07 };   /* REG0C: watchdog, boost, NTC */
    uint32_t now = 1000;
    for (size_t fault = 0; fault < sizeof FAULTS; fault++) {
        chip.registers[0x0C] = FAULTS[fault];
        ok(power_monitor_sample(&monitor, now += 1000) && monitor.reading.fault == 1, "an input, thermal, safety-timer or battery fault is a fault");
    }
    for (size_t other = 0; other < sizeof OTHERS; other++) {
        chip.registers[0x0C] = OTHERS[other];
        ok(power_monitor_sample(&monitor, now += 1000) && monitor.reading.fault == 0, "the watchdog, the boost and the thermistor are none of the charge");
    }
}

/* ---- What every chip shares ---- */

static void kept_and_dropped(void)
{
    chip_t chip = an_axp(0x41);
    power_monitor_t monitor;
    opened(&monitor, &chip, &POWER_AXP202, NULL);
    chip.failing = 1;
    ok(!power_monitor_sample(&monitor, 0) && !strcmp(battery_of(&monitor), ""), "a failed first read has nothing to keep");
    power_monitor_sample(&monitor, 1);
    put_count(&chip, 0x78, 3600, 4);
    chip.failing = 1;
    ok(power_monitor_sample(&monitor, 2) && monitor.reading.millivolts == 3850, "one failed read keeps the last reading whole");
    chip.failing = 1;
    ok(!power_monitor_sample(&monitor, 3) && !strcmp(battery_of(&monitor), ""), "two in a row drop it");
    ok(power_monitor_sample(&monitor, 4) && monitor.reading.millivolts == 3960, "a good read brings it back");
    chip.failing = 1;
    ok(power_monitor_sample(&monitor, 5), "and one failure after it keeps the reading again");

    chip = a_max17048(0x0010);
    opened(&monitor, &chip, &POWER_MAX17048, NULL);
    power_monitor_sample(&monitor, 0xFFFFFF00u);
    put_word(&chip, 0x04, 63 * 256);
    power_monitor_sample(&monitor, 0x00F0u);
    ok(monitor.reading.percent == 64, "a clock that wraps still waits its 500 ms");
    power_monitor_sample(&monitor, 0x0100u);
    ok(monitor.reading.percent == 63, "and reads once they are over");
}

/* A status pin's facts stand where the pack's chip knows nothing of charging. */
static void beside_a_pin(void)
{
    chip_t chip = a_max17048(0x0010);
    power_monitor_t monitor;
    power_report_t report = { .charging = 0, .external = 1, .fault = -1 };
    opened(&monitor, &chip, &POWER_MAX17048, NULL);
    power_monitor_sample(&monitor, 0);
    power_monitor_report(&monitor, &report);
    ok(report.has_battery && report.charging == 0 && report.external == 1, "a gauge leaves what the charger's pins said");
}

int main(void)
{
    ti_gauge(&BQ27220, &BQ27427);
    ti_gauge(&BQ27427, &BQ27220);
    max17048();
    axp192();
    axp202();
    axp2101();
    pmic_identity();
    sy6970_start();
    sy6970_reading();
    kept_and_dropped();
    beside_a_pin();
    printf("power_chips: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
