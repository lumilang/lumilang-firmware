/* @req DEV-32 @req HW-47 @req DEV-67. The AHT20 and the AHT30: power the rail, wait, check the status, trigger, wait, read, power
 * it off. Steps are short so the sensor's esp_timer chain drives them; no task, eight bytes of state. */

#include "aht20.h"
#include "climate.h"

enum { STAGE_IDLE = CLIMATE_STAGE_IDLE, STAGE_WARM, STAGE_RESET_READ, STAGE_RESET_WRITE, STAGE_CONVERT };
enum { WARM_MS = 100, CONVERT_MS = 80, RESET_READ_MS = 5, RESET_WRITE_MS = 10, RESET_TRIES = 2 };

/* The registers the AHT20's start-up routine resets when the status is not ready (V1.0.03 section 7.4, ASAIR's sample code). */
static const uint8_t RESET_REGISTERS[] = {0x1B, 0x1C, 0x1E};

typedef struct {
    climate_state_t climate;
    uint8_t tries, resets, reset_index, kept[2];
} aht20_state_t;

/* The first step finds out whether the chip answers: it is powered only then. */
static bool aht20_open(sensor_part_t *sensor, void *state)
{
    (void) sensor;
    ((aht20_state_t *) state)->resets = RESET_TRIES;
    return true;
}

/* The AHT30's manual defines no repair command, so only the AHT20 resets its registers. */
static bool aht30_open(sensor_part_t *sensor, void *state)
{
    (void) sensor;
    (void) state;
    return true;
}

/* Starts resetting the register at reset_index: write it 00 00, read it 5 ms on. */
static uint32_t reset_start(sensor_part_t *sensor, aht20_state_t *aht20)
{
    const uint8_t clear[3] = {RESET_REGISTERS[aht20->reset_index], 0, 0};
    aht20->climate.stage = STAGE_RESET_READ;
    return i2c_part_transfer(sensor->part, clear, 3, NULL, 0) ? RESET_READ_MS : climate_miss(sensor, &aht20->climate, "reset refused");
}

static uint32_t aht20_step(sensor_part_t *sensor, void *state)
{
    static const uint8_t trigger[3] = {0xAC, 0x33, 0x00};
    aht20_state_t *aht20 = state;
    climate_state_t *climate = &aht20->climate;
    uint8_t frame[7];
    switch (climate->stage) {
    case STAGE_IDLE:
        aht20->tries = 0;
        sensor_rail_switch(sensor, true);
        climate->stage = STAGE_WARM;
        return WARM_MS;
    case STAGE_WARM:
        if (!i2c_part_transfer(sensor->part, NULL, 0, frame, 1)) {
            return climate_miss(sensor, climate, "no answer");
        }
        climate->answered = true;
        if ((frame[0] & AHT20_READY) != AHT20_READY) {
            if (aht20->tries++ >= aht20->resets) {
                return climate_miss(sensor, climate, "not ready");
            }
            aht20->reset_index = 0;
            return reset_start(sensor, aht20);
        }
        climate->stage = STAGE_CONVERT;
        return i2c_part_transfer(sensor->part, trigger, 3, NULL, 0) ? CONVERT_MS : climate_miss(sensor, climate, "trigger refused");
    case STAGE_RESET_READ:
        if (!i2c_part_transfer(sensor->part, NULL, 0, frame, 3)) {
            return climate_miss(sensor, climate, "reset unread");
        }
        aht20->kept[0] = frame[1], aht20->kept[1] = frame[2];
        climate->stage = STAGE_RESET_WRITE;
        return RESET_WRITE_MS;
    case STAGE_RESET_WRITE: {
        uint8_t reset = RESET_REGISTERS[aht20->reset_index];
        frame[0] = (uint8_t) (0xB0 | reset), frame[1] = aht20->kept[0], frame[2] = aht20->kept[1];
        if (!i2c_part_transfer(sensor->part, frame, 3, NULL, 0)) {
            return climate_miss(sensor, climate, "reset refused");
        }
        if (++aht20->reset_index == sizeof RESET_REGISTERS) {
            climate->stage = STAGE_WARM;   /* the status again, 10 ms on */
            return RESET_WRITE_MS;
        }
        return reset_start(sensor, aht20);
    }
    default:
        break;
    }
    int16_t temperature;
    uint16_t humidity;
    if (!i2c_part_transfer(sensor->part, NULL, 0, frame, 7) || !aht20_decode(frame, &temperature, &humidity)) {
        return climate_miss(sensor, climate, "bad frame");
    }
    return climate_store(sensor, climate, temperature, humidity);
}

const sensor_driver_t AHT20_DRIVER = {
    BOARD_IO_PART_AHT20, sizeof(aht20_state_t), {&READING_TEMPERATURE, &READING_HUMIDITY}, aht20_open, aht20_step,
};

const sensor_driver_t AHT30_DRIVER = {
    BOARD_IO_PART_AHT30, sizeof(aht20_state_t), {&READING_TEMPERATURE, &READING_HUMIDITY}, aht30_open, aht20_step,
};
