/* @req PWR-8 @req HW-172 @req PWR-10. The INA226 reading against raw register values worked out by hand from TI SBOS547C (bus
 * 1.25 mV a count, shunt 2.5 uV a count, the MODE bits and conversion times of 7.1.1), never from the code under
 * test; and the rate at which a panel that stays awake reports, over a fake clock.
 *
 *     cc -Wall -Wextra -Werror -o test_power_monitor test_power_monitor.c ../main/power_monitor.c ../main/power_battery.c \
 *        ../main/power_report.c ../main/power_state.c ../../components/board_io/board_io_part.c -I../main -I../../components/board_io/include
 */
#include <stdio.h>
#include <string.h>

#include "power_monitor.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* A fake INA226: its registers, how many of the next reads and writes fail, and, as the part does (6.3.1), the bus
 * value from before a power-down until a conversion completes after the mode is set back. */
typedef struct {
    uint16_t manufacturer, bus, shunt, configuration;
    uint16_t held_bus;             /* what the part shows until `converted_after` microseconds were waited */
    uint32_t converted_after, waited;
    int failing, failing_writes;
    int reads, writes;
} chip_t;

static bool chip_read(void *context, uint8_t register_index, uint16_t *value)
{
    chip_t *chip = context;
    chip->reads++;
    if (chip->failing > 0) {
        chip->failing--;
        return false;
    }
    uint16_t bus = chip->waited >= chip->converted_after ? chip->bus : chip->held_bus;
    *value = register_index == POWER_MONITOR_REGISTER_MANUFACTURER ? chip->manufacturer : register_index == POWER_MONITOR_REGISTER_BUS ? bus
           : register_index == POWER_MONITOR_REGISTER_SHUNT ? chip->shunt
           : register_index == POWER_MONITOR_REGISTER_CONFIGURATION ? chip->configuration : 0xDEAD;
    return true;
}

static bool chip_write(void *context, uint8_t register_index, uint16_t value)
{
    chip_t *chip = context;
    if (chip->failing_writes > 0) {
        chip->failing_writes--;
        return false;
    }
    chip->writes++;
    if (register_index == POWER_MONITOR_REGISTER_CONFIGURATION) chip->configuration = value;
    return true;
}

static void chip_wait(void *context, uint32_t microseconds)
{
    ((chip_t *) context)->waited += microseconds;
}

#define CHIP_IO(chip) { &(chip), chip_read, chip_write, chip_wait }
#define CONTINUOUS POWER_MONITOR_CONFIGURATION_RESET

static board_io_part_t part_of(const char *text)
{
    board_io_part_t parts[BOARD_IO_PART_MAX];
    int count = board_io_part_parse(text, parts);
    return count == 1 ? parts[0] : (board_io_part_t) {0};
}

static void conversions(void)
{
    ok(power_monitor_bus_millivolts(0x1730) == 7420, "bus 0x1730 is 5936 counts of 1.25 mV: 7420 mV");
    ok(power_monitor_bus_millivolts(0) == 0, "bus 0 is 0 mV");
    ok(power_monitor_bus_millivolts(1) == 1 && power_monitor_bus_millivolts(2) == 3, "1.25 mV rounds to 1, 2.5 mV to 3");
    ok(power_monitor_bus_millivolts(0x7FFF) == 40959, "the full scale 40958.75 mV rounds to 40959");
    ok(power_monitor_bus_millivolts(0x8010) == 20, "bit 15, always 0 on the part, is not read: 0x8010 is 16 counts");
    ok(power_monitor_shunt_milliamperes(256, 5000) == 128, "256 counts are 640 uV, over 5 milliohms 128 mA");
    ok(power_monitor_shunt_milliamperes(-256, 5000) == -128, "and -256 counts -128 mA");
    ok(power_monitor_shunt_milliamperes(1, 5000) == 1 && power_monitor_shunt_milliamperes(-1, 5000) == -1, "half a milliamp rounds away from zero");
    ok(power_monitor_shunt_milliamperes(32767, 5000) == 16384 && power_monitor_shunt_milliamperes(-32768, 5000) == -16384,
       "the full scale, 81.92 mV over 5 milliohms, is 16384 mA either way");
    ok(power_monitor_shunt_milliamperes(4000, 100000) == 100, "10 mV over 0.1 ohm is 100 mA");
}

static void start(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = CONTINUOUS };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    ok(power_monitor_start(&monitor, &part, &io) && monitor.started, "a part answering TI's manufacturer id starts");
    chip.manufacturer = 0x1234;
    ok(!power_monitor_start(&monitor, &part, &io) && !monitor.started && !power_monitor_sample(&monitor, &io), "another answer starts no reading");
    chip.manufacturer = POWER_MONITOR_MANUFACTURER_ID;
    chip.failing = 1;
    ok(!power_monitor_start(&monitor, &part, &io), "nor does no answer");
    ok(!power_monitor_start(&monitor, NULL, &io), "nor a line with no INA226");
    ok(chip.writes == 0, "a part already converting continuously is not written");
}

static void conversion_times(void)
{
    ok(power_monitor_conversion_microseconds(0x4127) == 2240, "the reset value: 1.1 ms bus and 1.1 ms shunt, 1 average, and 40 us out of power-down");
    ok(power_monitor_conversion_microseconds(0x4527) == 35240, "AVG 010 is 16 averages: 16 x 2.2 ms + 40 us");
    ok(power_monitor_conversion_microseconds(0x4007) == 320, "VBUSCT and VSHCT 000 are 140 us each");
    ok(power_monitor_conversion_microseconds(0x4FFF) == 16883752, "the slowest, 1024 x 2 x 8.244 ms + 40 us");
}

/* A sleep powered the part down; the next boot must set it converting and wait, or it reports the pack from before the sleep. */
static void wake_from_power_down(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = 0x4520, .held_bus = 0x1730, .bus = 0x1800,
                    .converted_after = 35240 };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    ok(power_monitor_start(&monitor, &part, &io) && chip.configuration == 0x4527, "a powered-down part is set to shunt and bus continuous, its averaging kept");
    ok(chip.waited == 35240, "and waited on for one averaged conversion");
    ok(power_monitor_sample(&monitor, &io) && monitor.millivolts == 7680, "so the first reading is the pack now, not the 7420 mV from before the sleep");
    chip = (chip_t) { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = 0x4124 };
    ok(power_monitor_start(&monitor, &part, &io) && chip.configuration == 0x4127, "MODE 100 is a power-down too");
    chip = (chip_t) { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = 0x4120, .failing_writes = 1 };
    ok(!power_monitor_start(&monitor, &part, &io) && !monitor.started, "a part that cannot be set converting starts no reading");
    chip = (chip_t) { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = CONTINUOUS };
    ok(power_monitor_start(&monitor, &part, &io) && chip.waited == 0 && chip.writes == 0, "nor is a converting part written or waited on");
}

static void power_down(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .configuration = 0x4527, .bus = 0x1730 };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    power_monitor_start(&monitor, &part, &io);
    power_monitor_sample(&monitor, &io);
    ok(power_monitor_power_down(&monitor, &io) && chip.configuration == 0x4520, "a deep sleep writes MODE 000, power-down, and keeps the other bits");
    ok(!monitor.started && !power_monitor_sample(&monitor, &io), "and the monitor stops: a powered-down part only repeats itself");
    int writes = chip.writes;
    ok(!power_monitor_power_down(&monitor, &io) && chip.writes == writes, "a monitor that is not started writes nothing");
    chip.configuration = 0x4527;
    power_monitor_start(&monitor, &part, &io);
    chip.failing = 1;
    ok(power_monitor_power_down(&monitor, &io) && chip.configuration == 0x4120, "a configuration that cannot be read is written as the reset value, powered down");
    power_monitor_start(&monitor, &part, &io);
    chip.failing_writes = 1;
    ok(!power_monitor_power_down(&monitor, &io), "a failed write says so");
}

static void sampling(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:-1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .bus = 0x1730, .shunt = 0xFF00, .configuration = CONTINUOUS };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    power_monitor_start(&monitor, &part, &io);
    chip.failing = 1;
    ok(!power_monitor_sample(&monitor, &io), "a failed first read has nothing to keep");
    ok(power_monitor_sample(&monitor, &io) && monitor.millivolts == 7420 && monitor.milliamperes == 128,
       "a good read: 7420 mV, and -256 counts read +128 mA where charging reads negative");
    chip.failing = 1;
    chip.bus = 0x1800;
    ok(power_monitor_sample(&monitor, &io) && monitor.millivolts == 7420, "one failed read keeps the last reading");
    chip.failing = 1;
    ok(!power_monitor_sample(&monitor, &io) && !monitor.has_reading, "two in a row drop it");
    ok(power_monitor_sample(&monitor, &io) && monitor.millivolts == 7680 && monitor.failures == 0, "the next good read brings it back");
    chip.failing = 1;
    ok(power_monitor_sample(&monitor, &io), "and one failure after it keeps the reading again");
}

static void reporting(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .bus = 0x1730, .shunt = 0xFF00, .configuration = CONTINUOUS };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    power_report_t report = { .charging = -1 };
    power_monitor_start(&monitor, &part, &io);
    power_monitor_report(&monitor, &report);
    ok(!report.has_battery, "a monitor with no reading reports no battery");
    power_monitor_sample(&monitor, &io);
    power_monitor_report(&monitor, &report);
    ok(report.has_battery && report.battery_millivolts == 7420 && report.has_current && report.battery_milliamperes == -128,
       "a board with a monitor and no divider reports the pack: 7420 mV, draining 128 mA");
    ok(report.battery_percent == 17, "two cells at 7420 mV read the curve at 3710 mV, 17 %, not a full single cell");
    char json[POWER_REPORT_JSON_MAX];
    ok(power_report_json(&report, json, sizeof json) && strstr(json, "\"batt\":{\"mv\":7420,\"pct\":17,\"ma\":-128}"), "up/power carries ma");
    part = part_of("ina226:touch:0x41:-:5000:0:2");
    power_monitor_start(&monitor, &part, &io);
    power_monitor_sample(&monitor, &io);
    report = (power_report_t) { .charging = -1 };
    power_monitor_report(&monitor, &report);
    ok(report.has_battery && !report.has_current && power_report_json(&report, json, sizeof json) && !strstr(json, "\"ma\""),
       "an unknown orientation reports the voltage and no ma");
}

/* A gauge whose bus carries no pack reads 0 V, and is no battery. */
static void no_pack(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .bus = 0, .shunt = 0, .configuration = CONTINUOUS };
    power_monitor_io_t io = CHIP_IO(chip);
    power_monitor_t monitor;
    power_report_t report = { .charging = -1 };
    power_monitor_start(&monitor, &part, &io);
    ok(power_monitor_sample(&monitor, &io), "an empty bus still reads");
    power_monitor_report(&monitor, &report);
    ok(!report.has_battery && !report.has_current, "0 V on the bus reports no battery and no current");
    chip.bus = 0x0E00;
    power_monitor_sample(&monitor, &io);
    power_monitor_report(&monitor, &report);
    ok(!report.has_battery, "4.48 V on two cells is 2.24 V a cell: no pack");
    chip.bus = 0x1730;
    power_monitor_sample(&monitor, &io);
    power_monitor_report(&monitor, &report);
    ok(report.has_battery && report.battery_percent == 17, "a 7.4 V pack on two cells reports");
}

static power_report_t pack(uint8_t percent, int32_t milliamperes)
{
    return (power_report_t) { .charging = -1, .has_battery = true, .battery_millivolts = 7400, .battery_percent = percent,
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
    sampling();
    reporting();
    no_pack();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
