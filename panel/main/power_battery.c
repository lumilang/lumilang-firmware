/* @req PWR-4 @req HW-132 @req PWR-10 */
#include "power_battery.h"

static bool in_range(int value, int low, int high)
{
    return value >= low && value <= high;
}

bool power_battery_declared(const power_battery_pins_t *pins)
{
    return pins->adc >= 0 && pins->divider_hundredths > 0 && in_range(pins->chemistry, 0, POWER_CHEMISTRY_COUNT - 1);
}

static void sort_up(uint32_t *values, int count)
{
    for (int later = 1; later < count; later++) {
        uint32_t held = values[later];
        int earlier = later - 1;
        while (earlier >= 0 && values[earlier] > held) {
            values[earlier + 1] = values[earlier];
            earlier--;
        }
        values[earlier + 1] = held;
    }
}

bool power_battery_is_cell(uint32_t cell_millivolts)
{
    return cell_millivolts >= POWER_BATTERY_CELL_MIN_MILLIVOLTS && cell_millivolts <= POWER_BATTERY_CELL_MAX_MILLIVOLTS;
}

bool power_battery_sample(const power_battery_pins_t *pins, const power_battery_io_t *io, uint16_t *millivolts)
{
    if (!power_battery_declared(pins)) return false;
    uint32_t reads[POWER_BATTERY_SAMPLES];
    int good = 0;
    if (pins->enable >= 0) {
        io->enable(io->context, pins->enable, true);
        io->wait_ms(io->context, POWER_BATTERY_SETTLE_MS);
    }
    for (int index = 0; index < POWER_BATTERY_SAMPLES; index++)
        if (io->read_millivolts(io->context, pins->adc, &reads[good])) good++;
    if (pins->enable >= 0) io->enable(io->context, pins->enable, false);
    if (good < POWER_BATTERY_SAMPLES_MIN) return false;
    sort_up(reads, good);
    if (reads[good * 3 / 4] - reads[good / 4] > POWER_BATTERY_SPREAD_MILLIVOLTS) return false;
    uint64_t scaled = (uint64_t) reads[good / 2] * (uint64_t) pins->divider_hundredths / 100u;
    *millivolts = scaled > UINT16_MAX ? UINT16_MAX : (uint16_t) scaled;
    return power_battery_is_cell(*millivolts);
}

typedef struct {
    uint16_t millivolts;
    uint8_t percent;
} curve_point_t;

/* A single-cell LiPo at rest, a typical figure and not this cell's. */
static const curve_point_t LITHIUM_CURVE[] = {
    { 3300, 0 }, { 3500, 5 }, { 3700, 15 }, { 3790, 30 }, { 3870, 50 }, { 3980, 70 }, { 4100, 90 }, { 4200, 100 },
};

uint8_t power_battery_percent(int chemistry, uint16_t millivolts)
{
    if (chemistry != POWER_CHEMISTRY_LIPO) return 0;
    int count = (int) (sizeof LITHIUM_CURVE / sizeof LITHIUM_CURVE[0]);
    if (millivolts <= LITHIUM_CURVE[0].millivolts) return LITHIUM_CURVE[0].percent;
    for (int index = 1; index < count; index++) {
        if (millivolts > LITHIUM_CURVE[index].millivolts) continue;
        uint32_t span = (uint32_t) (LITHIUM_CURVE[index].millivolts - LITHIUM_CURVE[index - 1].millivolts);
        uint32_t rise = (uint32_t) (LITHIUM_CURVE[index].percent - LITHIUM_CURVE[index - 1].percent);
        uint32_t along = (uint32_t) (millivolts - LITHIUM_CURVE[index - 1].millivolts);
        return (uint8_t) (LITHIUM_CURVE[index - 1].percent + (along * rise + span / 2) / span);
    }
    return LITHIUM_CURVE[count - 1].percent;
}

bool power_battery_below_floor(uint16_t millivolts)
{
    return millivolts < POWER_BATTERY_FLOOR_MILLIVOLTS;
}

bool power_battery_allows_update(uint8_t percent)
{
    return percent >= POWER_BATTERY_UPDATE_MIN_PERCENT;
}

uint32_t power_battery_hold_seconds(bool has_battery, uint8_t percent, uint32_t requested, bool forced)
{
    if (!has_battery || requested == 0) {
        return requested;
    }
    if (!power_battery_allows_update(percent)) {
        return 0;
    }
    return !forced && requested > POWER_BATTERY_HOLD_MAX_SECONDS ? POWER_BATTERY_HOLD_MAX_SECONDS : requested;
}
