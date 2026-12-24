/* @req PWR-8 @req HW-172 @req PWR-10. The INA226 reading against raw register values worked out by hand from TI SBOS547C (bus
 * 1.25 mV a count, shunt 2.5 uV a count, the MODE bits and conversion times of 7.1.1), never from the code under
 * test; and the rate at which a panel that stays awake reports, over a fake clock.
 *
 *     cc -Wall -Wextra -Werror -o test_power_monitor test_power_monitor.c ../main/power_monitor.c ../main/power_ina226.c \
 *        ../main/power_battery.c ../main/power_report.c ../main/power_state.c ../../components/board_io/board_io_part.c -I../main -I../../components/board_io/include
 */
#include "power_chip_fake.h"
#include "power_ina226.h"

#define CONTINUOUS POWER_INA226_CONFIGURATION_RESET

/* An INA226: TI's id, a configuration, and the bus and shunt counts. */
static chip_t an_ina226(uint16_t configuration, uint16_t bus, uint16_t shunt)
{
    chip_t chip = { .words = true };
    put_word(&chip, POWER_INA226_REGISTER_MANUFACTURER, POWER_INA226_MANUFACTURER_ID);
    put_word(&chip, POWER_INA226_REGISTER_CONFIGURATION, configuration);
    put_word(&chip, POWER_INA226_REGISTER_BUS, bus);
    put_word(&chip, POWER_INA226_REGISTER_SHUNT, shunt);
    return chip;
}

static uint16_t configuration_of(const chip_t *chip) { return (uint16_t) (chip->registers[0] << 8 | chip->registers[1]); }

static board_io_part_t part_of(const char *text)
{
    board_io_part_t parts[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(text, parts);
    return count == 1 ? parts[0] : (board_io_part_t) {0};
}

static void conversions(void)
{
    ok(power_ina226_bus_millivolts(0x1730) == 7420, "bus 0x1730 is 5936 counts of 1.25 mV: 7420 mV");
    ok(power_ina226_bus_millivolts(0) == 0, "bus 0 is 0 mV");
    ok(power_ina226_bus_millivolts(1) == 1 && power_ina226_bus_millivolts(2) == 3, "1.25 mV rounds to 1, 2.5 mV to 3");
    ok(power_ina226_bus_millivolts(0x7FFF) == 40959, "the full scale 40958.75 mV rounds to 40959");
    ok(power_ina226_bus_millivolts(0x8010) == 20, "bit 15, always 0 on the part, is not read: 0x8010 is 16 counts");
    ok(power_ina226_shunt_milliamperes(256, 5000) == 128, "256 counts are 640 uV, over 5 milliohms 128 mA");
    ok(power_ina226_shunt_milliamperes(-256, 5000) == -128, "and -256 counts -128 mA");
    ok(power_ina226_shunt_milliamperes(1, 5000) == 1 && power_ina226_shunt_milliamperes(-1, 5000) == -1, "half a milliamp rounds away from zero");
    ok(power_ina226_shunt_milliamperes(32767, 5000) == 16384 && power_ina226_shunt_milliamperes(-32768, 5000) == -16384,
       "the full scale, 81.92 mV over 5 milliohms, is 16384 mA either way");
    ok(power_ina226_shunt_milliamperes(4000, 100000) == 100, "10 mV over 0.1 ohm is 100 mA");
}

static void start(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = an_ina226(CONTINUOUS, 0, 0);
    power_monitor_t monitor;
    ok(opened(&monitor, &chip, &POWER_INA226, &part), "a part answering TI's manufacturer id starts");
    ok(chip.writes == 0 && chip.waited == 0, "a part already converting continuously is not written or waited on");
    put_word(&chip, POWER_INA226_REGISTER_MANUFACTURER, 0x1234);
    ok(!opened(&monitor, &chip, &POWER_INA226, &part) && chip.writes == 0, "another answer starts no reading");
    chip = an_ina226(CONTINUOUS, 0, 0);
    chip.failing = 1;
    ok(!opened(&monitor, &chip, &POWER_INA226, &part), "nor does no answer");
}

static void conversion_times(void)
{
    ok(power_ina226_conversion_microseconds(0x4127) == 2240, "the reset value: 1.1 ms bus and 1.1 ms shunt, 1 average, and 40 us out of power-down");
    ok(power_ina226_conversion_microseconds(0x4527) == 35240, "AVG 010 is 16 averages: 16 x 2.2 ms + 40 us");
    ok(power_ina226_conversion_microseconds(0x4007) == 320, "VBUSCT and VSHCT 000 are 140 us each");
    ok(power_ina226_conversion_microseconds(0x4FFF) == 16883752, "the slowest, 1024 x 2 x 8.244 ms + 40 us");
}

/* A sleep powered the part down: the bus value from before it stands until a conversion completes (6.3.1). */
static void converted(chip_t *chip)
{
    if (chip->waited >= 35240) put_word(chip, POWER_INA226_REGISTER_BUS, 0x1800);
}

static void wake_from_power_down(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = an_ina226(0x4520, 0x1730, 0);
    power_monitor_t monitor;
    chip.settle = converted;
    ok(opened(&monitor, &chip, &POWER_INA226, &part) && configuration_of(&chip) == 0x4527, "a powered-down part is set to shunt and bus continuous, its averaging kept");
    ok(chip.waited == 35240, "and waited on for one averaged conversion");
    ok(power_monitor_sample(&monitor, 0) && monitor.reading.millivolts == 7680, "so the first reading is the pack now, not the 7420 mV from before the sleep");
    chip = an_ina226(0x4124, 0, 0);
    ok(opened(&monitor, &chip, &POWER_INA226, &part) && configuration_of(&chip) == 0x4127, "MODE 100 is a power-down too");
    chip = an_ina226(0x4120, 0, 0);
    chip.failing_writes = 1;
    ok(!opened(&monitor, &chip, &POWER_INA226, &part), "a part that cannot be set converting starts no reading");
}

static void power_down(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = an_ina226(0x4527, 0x1730, 0);
    power_monitor_t monitor;
    opened(&monitor, &chip, &POWER_INA226, &part);
    ok(POWER_INA226.power_down(&monitor) && configuration_of(&chip) == 0x4520, "a deep sleep writes MODE 000, power-down, and keeps the other bits");
    chip.failing = 1;
    ok(POWER_INA226.power_down(&monitor) && configuration_of(&chip) == 0x4120, "a configuration that cannot be read is written as the reset value, powered down");
    chip.failing_writes = 1;
    ok(!POWER_INA226.power_down(&monitor), "a failed write says so");
}

static void reporting(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = an_ina226(CONTINUOUS, 0x1730, 0xFF00);
    power_monitor_t monitor;
    opened(&monitor, &chip, &POWER_INA226, &part);
    ok(!strcmp(battery_of(&monitor), ""), "a monitor with no reading reports no battery");
    power_monitor_sample(&monitor, 0);
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":7420,\"pct\":17,\"ma\":-128}"),
       "the pack drains 128 mA at 7420 mV; two cells read the curve at 3710 mV, 17 %, not a full single cell; nothing of a charger");
    chip.failing = 1;
    put_word(&chip, POWER_INA226_REGISTER_BUS, 0x1800);
    ok(power_monitor_sample(&monitor, 0) && monitor.reading.millivolts == 7420, "one failed read keeps the last reading");
    chip.failing = 1;
    ok(!power_monitor_sample(&monitor, 0), "two in a row drop it");
    ok(power_monitor_sample(&monitor, 0) && monitor.reading.millivolts == 7680, "the next good read, at once, brings it back");
    part = part_of("ina226:touch:0x41:-:5000:-1:2");
    chip = an_ina226(CONTINUOUS, 0x1730, 0xFF00);
    opened(&monitor, &chip, &POWER_INA226, &part);
    power_monitor_sample(&monitor, 0);
    ok(monitor.reading.milliamperes == 128, "-256 counts read +128 mA where charging reads negative");
    part = part_of("ina226:touch:0x41:-:5000:0:2");
    opened(&monitor, &chip, &POWER_INA226, &part);
    power_monitor_sample(&monitor, 0);
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":7420,\"pct\":17}"), "an unknown orientation reports the voltage and no ma");
}

/* A chip whose bus carries no pack reads 0 V, and is no battery. */
static void no_pack(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = an_ina226(CONTINUOUS, 0, 0);
    power_monitor_t monitor;
    opened(&monitor, &chip, &POWER_INA226, &part);
    ok(power_monitor_sample(&monitor, 0) && !strcmp(battery_of(&monitor), ""), "an empty bus still reads, and 0 V is no battery");
    put_word(&chip, POWER_INA226_REGISTER_BUS, 0x0E00);
    power_monitor_sample(&monitor, 0);
    ok(!strcmp(battery_of(&monitor), ""), "4.48 V on two cells is 2.24 V a cell: no pack");
    put_word(&chip, POWER_INA226_REGISTER_BUS, 0x1730);
    power_monitor_sample(&monitor, 0);
    ok(!strcmp(battery_of(&monitor), "\"batt\":{\"mv\":7420,\"pct\":17,\"ma\":0}"), "a 7.4 V pack on two cells reports");
}

static power_report_t pack(uint8_t percent, int32_t milliamperes)
{
    return (power_report_t) { .charging = -1, .external = -1, .fault = -1, .has_battery = true, .battery_millivolts = 7400, .battery_percent = percent,
                              .has_current = true, .battery_milliamperes = milliamperes };
}

/* Each one-second pass of a panel that stays awake: the report goes when it is due and the transport takes it. */
static int passes(power_awake_t *awake, const power_report_t *reading, power_band_t band, uint32_t *now, uint32_t seconds)
{
    int sent = 0;
    for (uint32_t second = 0; second < seconds; second++) {
        *now += 1000;
        if (power_awake_due(awake, reading, band, *now)) {
            power_awake_sent(awake, reading, band, *now);
            sent++;
        }
    }
    return sent;
}

static void awake_first_report(void)
{
    power_awake_t awake = {0};
    power_report_t reading = pack(60, -400);
    uint32_t now = 1000;
    ok(power_awake_due(&awake, &reading, POWER_BAND_OK, now), "the first pass after boot has a report due");
    now += 4000;
    ok(power_awake_due(&awake, &reading, POWER_BAND_OK, now), "and it stays due while the transport refuses it (the network is late)");
    power_awake_sent(&awake, &reading, POWER_BAND_OK, now);
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 3600) == 0, "a steady pack sends nothing more in an hour");
    reading.has_battery = false;
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 1) == 1, "a lost reading is said at once");
    reading.has_battery = true;
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 9) == 0 && passes(&awake, &reading, POWER_BAND_OK, &now, 1) == 1,
       "and its return too, once 10 s have passed since the last report");
}

static void awake_events(void)
{
    power_awake_t awake = {0};
    power_report_t reading = pack(22, -400);
    uint32_t now = 0;
    passes(&awake, &reading, POWER_BAND_OK, &now, 20);
    ok(passes(&awake, &reading, POWER_BAND_LOW, &now, 1) == 1, "entering the low band is said at once");
    ok(passes(&awake, &reading, POWER_BAND_CRITICAL, &now, 9) == 0 && passes(&awake, &reading, POWER_BAND_CRITICAL, &now, 1) == 1,
       "and critical right after, but never within 10 s of the last report");
    reading = pack(18, 900);
    ok(passes(&awake, &reading, POWER_BAND_CRITICAL, &now, 10) == 0 && passes(&awake, &reading, POWER_BAND_CRITICAL, &now, 1) == 1,
       "a charger plugged in is said once the current has been positive for 10 s, the first positive pass and ten more");
    int sent = 0;
    for (int flip = 0; flip < 600; flip++) {
        power_report_t noise = pack(18, flip % 2 ? 1 : -1);
        sent += passes(&awake, &noise, POWER_BAND_CRITICAL, &now, 1);
    }
    ok(sent == 1, "a current that flips sign each second around zero is one drift report in ten minutes, not a report each 10 s");
}

static void awake_drift(void)
{
    power_awake_t awake = {0};
    power_report_t reading = pack(60, -400);
    uint32_t now = 0;
    passes(&awake, &reading, POWER_BAND_OK, &now, 1);
    reading.battery_milliamperes = -490;
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 59) == 0, "a current 22 % higher waits out the minute");
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 1) == 1, "and is said at 60 s");
    reading.battery_milliamperes = -540;
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 120) == 0, "a 10 % move is not news");
    reading.battery_percent = 57;
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 60) == 1, "3 points of charge are, at most once a minute");
    reading = pack(57, 0);
    passes(&awake, &reading, POWER_BAND_OK, &now, 120);
    ok(passes(&awake, &reading, POWER_BAND_OK, &now, 600) == 0, "a still current that stays still sends nothing");
    int sent = 0;
    for (int minute = 0; minute < 60; minute++) {
        reading = pack((uint8_t) (57 - minute / 2), -400 - minute * 200);
        sent += passes(&awake, &reading, POWER_BAND_OK, &now, 60);
    }
    ok(sent <= 60, "a pack whose current and charge move every minute is at most one report a minute");
}

int main(void)
{
    conversions();
    conversion_times();
    start();
    wake_from_power_down();
    power_down();
    awake_first_report();
    awake_events();
    awake_drift();
    reporting();
    no_pack();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
