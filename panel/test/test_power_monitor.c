/* @req PWR-8 @req HW-172. The INA226 reading against raw register values worked out by hand from TI SBOS547 (bus
 * 1.25 mV a count, shunt 2.5 uV a count), never from the code under test.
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

/* A fake INA226: its registers, and how many of the next reads fail. */
typedef struct {
    uint16_t manufacturer, bus, shunt;
    int failing;
    int reads;
} chip_t;

static bool chip_read(void *context, uint8_t register_index, uint16_t *value)
{
    chip_t *chip = context;
    chip->reads++;
    if (chip->failing > 0) {
        chip->failing--;
        return false;
    }
    *value = register_index == POWER_MONITOR_REGISTER_MANUFACTURER ? chip->manufacturer : register_index == POWER_MONITOR_REGISTER_BUS ? chip->bus
           : register_index == POWER_MONITOR_REGISTER_SHUNT ? chip->shunt : 0xDEAD;
    return true;
}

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
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID };
    power_monitor_io_t io = { &chip, chip_read };
    power_monitor_t monitor;
    ok(power_monitor_start(&monitor, &part, &io) && monitor.started, "a part answering TI's manufacturer id starts");
    chip.manufacturer = 0x1234;
    ok(!power_monitor_start(&monitor, &part, &io) && !monitor.started && !power_monitor_sample(&monitor, &io), "another answer starts no reading");
    chip.manufacturer = POWER_MONITOR_MANUFACTURER_ID;
    chip.failing = 1;
    ok(!power_monitor_start(&monitor, &part, &io), "nor does no answer");
    ok(!power_monitor_start(&monitor, NULL, &io), "nor a line with no INA226");
}

static void sampling(void)
{
    board_io_part_t part = part_of("ina226:touch:0x41:-:5000:-1:2");
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .bus = 0x1730, .shunt = 0xFF00 };
    power_monitor_io_t io = { &chip, chip_read };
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
    chip_t chip = { .manufacturer = POWER_MONITOR_MANUFACTURER_ID, .bus = 0x1730, .shunt = 0xFF00 };
    power_monitor_io_t io = { &chip, chip_read };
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

int main(void)
{
    conversions();
    start();
    sampling();
    reporting();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
