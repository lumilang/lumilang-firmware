/* @req DEV-51 @req HW-172 @req DEV-67. The VEML7700 reading against counts worked out by hand from Vishay's 84286 (register map) and
 * 84323 (resolution a count at 100 ms: x2 0.0336, x1 0.0672, x1/4 0.2688, x1/8 0.5376 lx; the correction above 1000 lx),
 * never from the code under test, and the integer conversion against the datasheet's formula in double over every raw
 * count; the gain stepping, a dead sensor going quiet, and the driver's reading in up/env's object.
 *
 *     cc -Wall -Wextra -Werror -o test_light_sensor test_light_sensor.c ../main/light_sensor.c ../components/reading/reading.c -I../components/reading/include -I../main \
 *        -I../../components/board_io/include
 */
#include <stdio.h>
#include <string.h>

#include "light_sensor.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* The corrected readings are the fixed-point polynomial's: within 0.0125 % of the value worked out by hand. */
static int near(uint32_t value, uint32_t expected)
{
    uint32_t error = value > expected ? value - expected : expected - value;
    return error * 8000ull <= expected;
}

/* A fake VEML7700: its registers by index, and how many of the next reads and writes fail. */
typedef struct {
    uint16_t registers[8];
    int failing, failing_writes;
} chip_t;

/* i2c_part.c's words, answered by the chip handed over as the part. */
bool i2c_part_read_word(void *part, uint8_t register_index, uint16_t *value)
{
    chip_t *chip = part;
    bool answers = chip->failing == 0 && register_index < 8;
    if (chip->failing > 0) chip->failing--;
    if (answers) *value = chip->registers[register_index];
    return answers;
}

bool i2c_part_write_word(void *part, uint8_t register_index, uint16_t value)
{
    chip_t *chip = part;
    bool takes = chip->failing_writes == 0 && register_index < 8;
    if (chip->failing_writes > 0) chip->failing_writes--;
    if (takes) chip->registers[register_index] = value;
    return takes;
}

#define IDENTITY(chip) (chip).registers[LIGHT_SENSOR_REGISTER_IDENTITY]
#define COUNT(chip) (chip).registers[LIGHT_SENSOR_REGISTER_LIGHT]
#define CONFIGURATION(chip) (chip).registers[LIGHT_SENSOR_REGISTER_CONFIGURATION]

static void test_arithmetic(void)
{
    ok(light_sensor_configuration(0) == 0x0800, "x2: ALS_GAIN 01, 100 ms, on");
    ok(light_sensor_configuration(1) == 0x0000, "x1: ALS_GAIN 00");
    ok(light_sensor_configuration(2) == 0x1800, "x1/4: ALS_GAIN 11");
    ok(light_sensor_configuration(3) == 0x1000, "x1/8: ALS_GAIN 10");
    ok(light_sensor_centilux(0, 0) == 0, "no light is 0 lx");
    ok(light_sensor_centilux(100, 0) == 336, "100 counts at x2 are 3.36 lx");
    ok(light_sensor_centilux(1000, 2) == 26880, "1000 counts at x1/4 are 268.80 lx");
    ok(near(light_sensor_centilux(4000, 2), 116101), "1075.2 lx at x1/4 corrects to 1161.01 lx");
    ok(near(light_sensor_centilux(5000, 3), 313194), "2688 lx at x1/8 corrects to 3131.94 lx");
    ok(light_sensor_centilux(65535, 3) == 12000000, "a full count is held at the datasheet's 120 klx");
}

/* The datasheet's formula in double over every count at every gain: the integer conversion must stay within 10 lx and 0.012 % of it
 * (a reading under 1000 lx is exact). Prints the largest error it finds. */
static void test_against_double_reference(void)
{
    static const double MICROLUX_PER_COUNT[LIGHT_SENSOR_GAIN_STEPS] = { 33600, 67200, 268800, 537600 };
    unsigned long differing = 0;
    uint32_t worst_centilux = 0;
    double worst_percent = 0;
    for (int gain_step = 0; gain_step < LIGHT_SENSOR_GAIN_STEPS; gain_step++) {
        for (uint32_t count = 0; count <= UINT16_MAX; count++) {
            double lux = count * MICROLUX_PER_COUNT[gain_step] / 1e6;
            if (lux > 1000.0) lux = ((6.0135e-13 * lux - 9.3924e-9) * lux + 8.1488e-5) * lux * lux + 1.0023 * lux;
            double scaled = lux * 100.0 + 0.5;
            uint32_t reference = scaled >= 12000000.0 ? 12000000u : (uint32_t) scaled;
            uint32_t centilux = light_sensor_centilux((uint16_t) count, gain_step);
            uint32_t error = centilux > reference ? centilux - reference : reference - centilux;
            differing += error != 0;
            if (error > worst_centilux) worst_centilux = error;
            if (reference > 0 && error * 100.0 / reference > worst_percent) worst_percent = error * 100.0 / reference;
        }
    }
    printf("light_sensor: integer conversion vs double over %d inputs: %lu differ, max error %u centilux (%.2f lx), %.5f %%\n",
           LIGHT_SENSOR_GAIN_STEPS * (UINT16_MAX + 1), differing, (unsigned) worst_centilux, worst_centilux / 100.0, worst_percent);
    ok(worst_centilux <= 1000, "no count is more than 10 lx from the double formula");
    ok(worst_percent < 0.012, "and none is more than 0.012 % from it");
}

static void test_gain_steps(void)
{
    ok(light_sensor_next_step(20000, 2) == 3, "near saturation: coarser");
    ok(light_sensor_next_step(65535, 3) == 3, "the coarsest stays");
    ok(light_sensor_next_step(50, 2) == 1, "a dim count: finer");
    ok(light_sensor_next_step(10, 0) == 0, "the finest stays");
    ok(light_sensor_next_step(3000, 0) == 1, "100.8 lx at x2 leaves the linear range: coarser");
    ok(light_sensor_next_step(1000, 1) == 1, "67.2 lx at x1 stays");
    ok(light_sensor_next_step(1000, 2) == 2, "268.8 lx at x1/4 stays");
}

static void test_start_and_sample(void)
{
    chip_t chip = { .registers = { [LIGHT_SENSOR_REGISTER_IDENTITY] = 0xC481, [LIGHT_SENSOR_REGISTER_LIGHT] = 1000 } };
    light_sensor_t sensor;

    ok(light_sensor_start(&sensor, &chip), "the VEML7700 answering 0x81 starts");
    ok(CONFIGURATION(chip) == 0x1800, "at x1/4, powered on");
    ok(!light_sensor_sample(&sensor, &chip) && sensor.centilux == LIGHT_SENSOR_NONE, "the first count, integrated while it started, is dropped");
    ok(light_sensor_sample(&sensor, &chip) && sensor.centilux == 26880, "1000 counts read 268.80 lx");

    COUNT(chip) = 20000;
    ok(light_sensor_sample(&sensor, &chip) && near(sensor.centilux, 678645), "20000 counts at x1/4 (5376 lx) read 6786.45 lx before the step");
    int32_t reading = sensor.centilux;
    ok(CONFIGURATION(chip) == 0x1000, "and the gain steps to x1/8");
    COUNT(chip) = 9999;
    ok(light_sensor_sample(&sensor, &chip) && sensor.centilux == reading, "the count integrated across the step is dropped, the reading kept");
    COUNT(chip) = 10000;
    ok(light_sensor_sample(&sensor, &chip) && sensor.centilux == reading, "the next count reads at x1/8");

    chip.failing = 1;
    ok(light_sensor_sample(&sensor, &chip) && sensor.centilux == reading, "one failed read keeps the reading");
    chip.failing = 2;
    light_sensor_sample(&sensor, &chip);
    ok(!light_sensor_sample(&sensor, &chip) && sensor.centilux == LIGHT_SENSOR_NONE, "two in a row drop it");
}

static void test_refusals(void)
{
    chip_t chip = { .registers = { [LIGHT_SENSOR_REGISTER_LIGHT] = 1000 } };
    light_sensor_t sensor;
    ok(!light_sensor_start(&sensor, &chip), "another identity does not start");
    IDENTITY(chip) = 0xC481;
    chip.failing = 1;
    ok(!light_sensor_start(&sensor, &chip), "no answer does not start");
    chip.failing_writes = 1;
    ok(!light_sensor_start(&sensor, &chip), "a refused configuration does not start");
}

/* @req DEV-67: the driver as sensor_attach.c steps it, its lux in up/env's object. */
static void test_driver(void)
{
    chip_t chip = { .registers = { [LIGHT_SENSOR_REGISTER_IDENTITY] = 0xC481, [LIGHT_SENSOR_REGISTER_LIGHT] = 1000 } };
    sensor_part_t part = { &chip, { reading_claim(&READING_ILLUMINANCE), NULL } };
    light_sensor_t state;
    char out[64];
    ok(LIGHT_SENSOR_DRIVER.chip == BOARD_IO_PART_VEML7700 && !LIGHT_SENSOR_DRIVER.kinds[1]
           && LIGHT_SENSOR_DRIVER.kinds[0] == &READING_ILLUMINANCE && LIGHT_SENSOR_DRIVER.state_size == sizeof state, "the driver's row");
    ok(LIGHT_SENSOR_DRIVER.open(&part, &state), "opens a VEML7700");
    ok(LIGHT_SENSOR_DRIVER.step(&part, &state) == 2000 && !reading_env_json(out, sizeof out), "the first count is dropped: nothing to publish");
    ok(LIGHT_SENSOR_DRIVER.step(&part, &state) == 2000 && reading_env_json(out, sizeof out) && !strcmp(out, "{\"lux\":268.80}"), "then lux alone");
    chip.failing = 2;
    LIGHT_SENSOR_DRIVER.step(&part, &state);
    LIGHT_SENSOR_DRIVER.step(&part, &state);
    ok(reading_env_json(out, sizeof out) && !strcmp(out, "{}"), "a dead sensor's lux leaves up/env");
    COUNT(chip) = 65535;
    CONFIGURATION(chip) = 0;
    state.gain_step = 3;
    LIGHT_SENSOR_DRIVER.step(&part, &state);
    ok(reading_env_json(out, sizeof out) && !strcmp(out, "{\"lux\":120000.00}"), "the brightest reading is written whole");
    reading_release(part.readings[0]);
    chip.registers[LIGHT_SENSOR_REGISTER_IDENTITY] = 0;
    ok(!LIGHT_SENSOR_DRIVER.open(&part, &state), "another chip at its address does not open");
}

int main(void)
{
    test_arithmetic();
    test_against_double_reference();
    test_gain_steps();
    test_start_and_sample();
    test_refusals();
    test_driver();
    printf("light_sensor: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
