/* @req DEV-44 @req DEV-68. Wake on motion over a fake BMI270, LSM6DS3TR-C and QMI8658: each sensor's start, the idle timer it wakes through
 * wake_poll_motion() and what it never does; an ICM-42607-P's start and samples; then the readings: how the panel is held and
 * whether it is moved. cc command in .github/workflows. */
#include <stdio.h>
#include <string.h>

#include "board_io_motion.h"
#include "reading.h"
#include "gesture.h"

#define REST_COUNTS 16384   /* 1 g on z at ±2 g */
#define THRESHOLD_COUNTS (BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY * 16384 / 1000)
#define DIM_MILLISECONDS 5000
#define OFF_MILLISECONDS 20000
#define PASS_MILLISECONDS 20

static int s_failures;

static void check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    s_failures += !ok;
}

static struct {
    uint8_t registers[128], configuration[BOARD_IO_MOTION_CONFIGURATION_BYTES];
    size_t configured_bytes;
    int writes, data_reads;
    bool refuses_configuration, silent, lsm6ds, reset_stuck;
    int unanswered_reads;   /* a BMA530's first transfer */
} s_chip;

static board_io_motion_t s_motion;

static bool fake_read(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    (void) context;
    if (s_chip.silent) return false;
    if (s_chip.unanswered_reads > 0) {
        s_chip.unanswered_reads--;
        return false;
    }
    s_chip.data_reads += register_address == 0x0C || register_address == 0x28 || register_address == 0x35 || register_address == 0x06
                         || register_address == 0x18;
    memcpy(data, &s_chip.registers[register_address], length);
    return true;
}

static bool fake_write(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    (void) context;
    if (s_chip.silent) return false;
    s_chip.writes++;
    if (s_chip.lsm6ds) {
        memcpy(&s_chip.registers[register_address], data, length);
        if (register_address == 0x12 && (data[0] & 1) && !s_chip.reset_stuck) {
            memset(&s_chip.registers[0x10], 0, 10);   /* CTRL1_XL..CTRL10_C to their defaults */
            s_chip.registers[0x12] = 0x04;            /* IF_INC on, SW_RESET cleared */
        }
        return true;
    }
    if (register_address == 0x5E) {
        s_chip.configured_bytes = length;
        memcpy(s_chip.configuration, data, length);
        return true;
    }
    memcpy(&s_chip.registers[register_address], data, length);
    if (register_address == 0x60 && data[0] == 0xB0 && !s_chip.refuses_configuration) {   /* a QMI8658's soft reset ends */
        s_chip.registers[0x4D] = 0x80;
        s_chip.registers[0x02] = 0x20;
    }
    if (register_address == 0x59 && data[0] == 1) {
        s_chip.registers[0x21] = s_chip.configured_bytes == BOARD_IO_MOTION_CONFIGURATION_BYTES && !s_chip.refuses_configuration;
    }
    return true;
}

static void fake_wait(void *context, uint32_t milliseconds) { (void) context; (void) milliseconds; }

/* x and z in counts at ±2 g, little-endian from `data`: 0x0C on a BMI270, 0x28 on an LSM6DS3TR-C, 0x35 on a QMI8658. */
static void place_at(uint8_t data, int x_counts, int z_counts)
{
    const int counts[3] = {x_counts, 0, z_counts};
    for (int axis = 0; axis < 3; axis++) {
        s_chip.registers[data + 2 * axis] = (uint8_t) counts[axis];
        s_chip.registers[data + 1 + 2 * axis] = (uint8_t) (counts[axis] >> 8);
    }
}

static void place(int x_counts, int z_counts) { place_at(0x0C, x_counts, z_counts); }

static bool start_chip(bool refuses_configuration, uint8_t identity)
{
    static uint8_t configuration[BOARD_IO_MOTION_CONFIGURATION_BYTES];
    for (int index = 0; index < BOARD_IO_MOTION_CONFIGURATION_BYTES; index++) configuration[index] = (uint8_t) (index * 7);
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.registers[0x00] = identity;
    s_chip.refuses_configuration = refuses_configuration;
    place(0, REST_COUNTS);
    const board_io_registers_t io = {NULL, fake_read, fake_write, fake_wait};
    bool started = board_io_motion_start(&s_motion, &io, configuration);
    return started && !memcmp(s_chip.configuration, configuration, sizeof configuration);
}

/* As motion_sensor_esp.c asks it: the sensor is read on every pass, and only a resting screen wakes. */
static bool poll(bool resting, uint32_t ms) { return board_io_motion_moved(&s_motion, ms) != 0 && resting; }

/* The UI task's passes up to `until`, as panel_gesture_service() makes them. */
static panel_present_t run(wake_t *machine, uint32_t *ms, uint32_t until)
{
    for (; *ms < until; *ms += PASS_MILLISECONDS) {
        wake_poll_motion(machine, poll, *ms);
        wake_tick(machine, *ms);
    }
    return wake_state(machine);
}

static void test_start(void)
{
    check(start_chip(false, 0x24), "a BMI270 takes the whole configuration and starts");
    check(s_chip.registers[0x7D] == 4 && s_chip.registers[0x7C] == 1 && s_chip.registers[0x41] == 0, "it is left measuring, in power save, at 2 g");
    check(!start_chip(false, 0x00) && s_chip.writes == 0, "another chip at the address is written nothing");
    check(!start_chip(true, 0x24), "a chip that does not take the configuration is not started");
    s_chip.silent = true;
    check(!board_io_motion_start(&s_motion, &s_motion.io, s_chip.configuration), "a silent address is not started");
}

/* A QMI8658 that answers `identity` and finishes its reset unless `stuck`. */
static bool start_qmi8658(uint8_t identity, bool stuck)
{
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.registers[0x00] = identity;
    s_chip.registers[0x02] = 0x20;   /* reads big-endian until told otherwise */
    s_chip.refuses_configuration = stuck;
    place_at(0x35, 0, REST_COUNTS);
    const board_io_registers_t io = {NULL, fake_read, fake_write, fake_wait};
    return board_io_motion_qmi8658_start(&s_motion, &io);
}

static void test_qmi8658(void)
{
    check(start_qmi8658(0x05, false), "a QMI8658 resets and starts");
    check(s_chip.registers[0x02] == 0x40 && s_chip.registers[0x03] == 0x0D && s_chip.registers[0x08] == 0x01,
          "it reads little-endian with its pins high-Z, measures ±2 g at 21 Hz in low power, the gyroscope off");
    check(!board_io_motion_moved(&s_motion, 1000) && s_chip.data_reads == 1, "its first sample is the rest, read from 0x35");
    place_at(0x35, THRESHOLD_COUNTS + 20, REST_COUNTS);
    check(board_io_motion_moved(&s_motion, 1100) > BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY && board_io_motion_moving(&s_motion, 1100),
          "motion past the threshold is motion, as on a BMI270");
    check(!start_qmi8658(0x24, false) && s_chip.writes == 0, "a BMI270 at its address is written nothing");
    check(!start_qmi8658(0x05, true), "a chip that does not finish its reset is not started");
    s_chip.silent = true;
    check(!board_io_motion_qmi8658_start(&s_motion, &s_motion.io), "a silent address is not started");
}

static bool start_lsm6ds(uint8_t identity, bool reset_stuck)
{
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.lsm6ds = true;
    s_chip.reset_stuck = reset_stuck;
    s_chip.registers[0x0F] = identity;
    s_chip.registers[0x10] = 0x60;   /* left at 416 Hz by an earlier owner */
    s_chip.registers[0x12] = 0x04;
    place_at(0x28, 0, REST_COUNTS);
    const board_io_registers_t io = {NULL, fake_read, fake_write, fake_wait};
    return board_io_motion_lsm6ds_start(&s_motion, &io);
}

static void test_lsm6ds(void)
{
    check(start_lsm6ds(0x6A, false), "an LSM6DS3TR-C starts");
    check(s_chip.registers[0x10] == 0x20 && s_chip.registers[0x12] == 0x44 && s_chip.registers[0x15] == 0x10,
          "it is reset and measures at 26 Hz, 2 g in low power, block data update set");
    check(!start_lsm6ds(0x69, false) && s_chip.writes == 0, "an LSM6DS3 (0x69) at the address is written nothing");
    check(!start_lsm6ds(0x24, false) && s_chip.writes == 0, "a BMI270 at the address is written nothing");
    check(!start_lsm6ds(0x6A, true) && s_chip.registers[0x15] == 0, "a chip whose reset does not finish is not started");
    s_chip.silent = true;
    check(!board_io_motion_lsm6ds_start(&s_motion, &s_motion.io), "a silent address is not started");

    wake_t machine;
    uint32_t ms = 0;
    start_lsm6ds(0x6A, false);
    wake_init(&machine, DIM_MILLISECONDS, OFF_MILLISECONDS, ms);
    check(run(&machine, &ms, 7000) == PANEL_PRESENT_DIM && s_chip.data_reads > 0, "a still one lets the screen dim");
    place_at(0x28, THRESHOLD_COUNTS, REST_COUNTS);
    check(run(&machine, &ms, 8000) == PANEL_PRESENT_DIM, "a change at the threshold is noise");
    place_at(0x28, -THRESHOLD_COUNTS - 20, REST_COUNTS);
    check(run(&machine, &ms, 8300) == PANEL_PRESENT_ACTIVE, "motion lights a dim screen");
}

static void test_wakes(void)
{
    wake_t machine;
    uint32_t ms = 0;
    start_chip(false, 0x24);
    wake_init(&machine, DIM_MILLISECONDS, OFF_MILLISECONDS, ms);
    place(3000, REST_COUNTS);
    check(run(&machine, &ms, 1500) == PANEL_PRESENT_ACTIVE && s_chip.data_reads > 0, "a lit screen reads the sensor");
    place(3000 + 3 * THRESHOLD_COUNTS, REST_COUNTS);
    check(run(&machine, &ms, 4000) == PANEL_PRESENT_ACTIVE && board_io_motion_moving(&s_motion, ms), "motion on a lit screen is a reading");
    check(run(&machine, &ms, 7000) == PANEL_PRESENT_DIM, "but not a touch: the idle timer runs on");
    place(3000 + 3 * THRESHOLD_COUNTS + THRESHOLD_COUNTS, REST_COUNTS - THRESHOLD_COUNTS);
    check(run(&machine, &ms, 8000) == PANEL_PRESENT_DIM, "a change at the threshold is noise");
    place(3000 + 3 * THRESHOLD_COUNTS + THRESHOLD_COUNTS + 20, REST_COUNTS);
    check(run(&machine, &ms, 8300) == PANEL_PRESENT_ACTIVE && !wake_eating(&machine), "motion lights a dim screen");
    check(run(&machine, &ms, 8300 + DIM_MILLISECONDS - 400) == PANEL_PRESENT_ACTIVE, "and restarts the idle timer");
    check(run(&machine, &ms, 40000) == PANEL_PRESENT_OFF, "a still sensor wakes neither a dim nor a dark screen");
    place(3000, REST_COUNTS);
    check(run(&machine, &ms, 40300) == PANEL_PRESENT_ACTIVE, "motion lights a dark screen");
}

static void test_limits(void)
{
    start_chip(false, 0x24);
    int wakes = 0;
    for (uint32_t ms = 2000; ms < 12000; ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS) {
        place(ms / BOARD_IO_MOTION_SAMPLE_MILLISECONDS % 2 ? 8000 : -8000, 0);   /* shaken without end */
        wakes += board_io_motion_moved(&s_motion, ms) != 0;
    }
    check(wakes >= 8 && wakes <= 10, "shaking for ten seconds wakes at most once a second");
    int reads = s_chip.data_reads;
    for (uint32_t ms = 12000; ms < 12100; ms += 5) board_io_motion_moved(&s_motion, ms);
    check(s_chip.data_reads - reads <= 1, "the sensor is read once in a sample period however fast the passes come");

    wake_t machine;
    uint32_t ms = 0;
    wake_init(&machine, 0, OFF_MILLISECONDS, ms);
    for (; ms <= OFF_MILLISECONDS; ms += PASS_MILLISECONDS) wake_tick(&machine, ms);
    wake_poll_motion(&machine, NULL, ms);
    check(wake_state(&machine) == PANEL_PRESENT_OFF, "a panel with no motion sensor stays dark");
}

/* An ICM-42607-P's sample: x, y and z high byte first from 0x0B. */
static void place_icm42670(int x_counts, int y_counts, int z_counts)
{
    const int counts[3] = {x_counts, y_counts, z_counts};
    for (int axis = 0; axis < 3; axis++) {
        s_chip.registers[0x0B + 2 * axis] = (uint8_t) (counts[axis] >> 8);
        s_chip.registers[0x0C + 2 * axis] = (uint8_t) counts[axis];
    }
}

static void test_icm42670(void)
{
    const board_io_registers_t io = {NULL, fake_read, fake_write, fake_wait};
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.registers[0x75] = 0x24;
    check(!board_io_motion_icm42670_start(&s_motion, &io) && s_chip.writes == 0, "another chip at the address is written nothing");
    s_chip.registers[0x75] = 0x67;
    check(board_io_motion_icm42670_start(&s_motion, &io), "an ICM-42670-P starts");
    s_chip.registers[0x75] = 0x60;
    check(board_io_motion_icm42670_start(&s_motion, &io) && s_chip.registers[0x21] == 0x6B && s_chip.registers[0x1F] == 0x02,
          "an ICM-42607-P is left measuring at 2 g and 25 Hz in low power, its gyroscope off");
    place_icm42670(INT16_MIN, INT16_MIN, INT16_MIN);
    uint32_t ms = 1000;
    check(!board_io_motion_moved(&s_motion, ms) && !s_motion.referenced, "its mark for no sample yet is no rest");
    place_icm42670(0, REST_COUNTS, 0);
    for (ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS; ms <= 2200; ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS) board_io_motion_moved(&s_motion, ms);
    check(board_io_motion_facing(&s_motion) == BOARD_IO_MOTION_FACING_Y_UP, "its samples read high byte first: held upright");
    place_icm42670(-REST_COUNTS, 3 * THRESHOLD_COUNTS, 0);
    check(board_io_motion_moved(&s_motion, ms) > BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY, "a turn moves it");
    for (ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS; ms <= 3400; ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS) board_io_motion_moved(&s_motion, ms);
    check(board_io_motion_facing(&s_motion) == BOARD_IO_MOTION_FACING_X_DOWN, "and a negative count reads as one: its right edge up");
}

/* @req DEV-44. A chip of board_io_motion.c's register table, its identity at `identity_register` and its samples from `data`. */
static bool start_row(board_io_part_chip_t chip, uint8_t identity_register, uint8_t identity, uint8_t data, int unanswered_reads)
{
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.registers[identity_register] = identity;
    s_chip.registers[0x30] = 0x0F;   /* the BMA530's accelerometer runs after power-up */
    s_chip.registers[0x32] = 0x0E;   /* at ±8 g */
    s_chip.unanswered_reads = unanswered_reads;
    place_at(data, 0, REST_COUNTS);
    const board_io_registers_t io = {NULL, fake_read, fake_write, fake_wait};
    return board_io_motion_row_start(&s_motion, &io, chip);
}

static void test_rows(void)
{
    check(start_row(BOARD_IO_PART_KXTJ3, 0x0F, 0x35, 0x06, 0) && s_chip.registers[0x21] == 0x01 && s_chip.registers[0x1B] == 0xC0,
          "a KXTJ3 starts at 25 Hz, then runs at ±2 g in high resolution");
    check(!board_io_motion_moved(&s_motion, 1000) && s_chip.data_reads == 1, "its first sample is the rest, read from 0x06");
    place_at(0x06, THRESHOLD_COUNTS + 20, REST_COUNTS);
    check(board_io_motion_moved(&s_motion, 1100) > BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY, "motion past the threshold is motion, as on a BMI270");
    check(start_row(BOARD_IO_PART_BMA530, 0x00, 0xC2, 0x18, 1) && s_chip.registers[0x31] == 0x24 && s_chip.registers[0x32] == 0x0C
              && s_chip.registers[0x30] == 0x0F, "a BMA530 starts past its unanswered first transfer, at 25 Hz and ±2 g, then runs");
    check(!board_io_motion_moved(&s_motion, 1000) && s_chip.data_reads == 1, "its first sample is the rest, read from 0x18");
    place_at(0x18, REST_COUNTS, 0);
    check(board_io_motion_moved(&s_motion, 1100) > BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY, "a quarter turn is motion");
    check(!start_row(BOARD_IO_PART_KXTJ3, 0x0F, 0x6A, 0x06, 0) && s_chip.writes == 0, "another chip at the KXTJ3's address is written nothing");
    check(!start_row(BOARD_IO_PART_BMA530, 0x00, 0xC2, 0x18, 2), "a BMA530 that answers neither transfer is not started");
    check(!start_row(BOARD_IO_PART_BMI270, 0x00, 0x24, 0x0C, 0) && s_chip.writes == 0, "a chip without a row is not started by it");
}

static void test_declared(void)
{
    static const char own[] = "bmi270:touch:0x69:-", others[] = "rx8130:touch:0x32:-", board_file[] = "bmi270:touch:0x68:-,rx8130:touch:0x32:-",
                      qst[] = "pcf85063:touch:0x51:-,qmi8658:touch:0x6b:-";
    check(board_io_part_source(others, qst, BOARD_IO_MOTION_CHIPS) == qst, "a board file's QMI8658 is a motion sensor too");
    check(board_io_part_source(own, board_file, BOARD_IO_MOTION_CHIPS) == own, "the line's sensor is the one opened");
    check(board_io_part_source(others, board_file, BOARD_IO_MOTION_CHIPS) == board_file, "a line that predates the sensor takes the board file's");
    check(!board_io_part_source("", board_file, BOARD_IO_MOTION_CHIPS), "an empty stored part stays none");
    check(!board_io_part_source(others, others, BOARD_IO_MOTION_CHIPS) && !board_io_part_source(others, "", BOARD_IO_MOTION_CHIPS) && !board_io_part_source("", "", BOARD_IO_MOTION_CHIPS),
          "no declared sensor: nothing to open, so no bus");
    static const char icm42670[] = "icm42670:touch:0x68:-";
    check(board_io_part_source(icm42670, "", BOARD_IO_MOTION_CHIPS) == icm42670, "an ICM-42607-P is a motion sensor too");
    static const char lsm6ds[] = "lsm6ds:touch:0x6a:-";
    check(board_io_part_source(lsm6ds, board_file, BOARD_IO_MOTION_CHIPS) == lsm6ds, "and so is an LSM6DS3TR-C");
    static const char kxtj3[] = "kxtj3:touch:0x0e:-,pcf85063:touch:0x51:-", bma530[] = "bma530:touch:0x18:-";
    check(board_io_part_source(others, kxtj3, BOARD_IO_MOTION_CHIPS) == kxtj3 && board_io_part_source(bma530, "", BOARD_IO_MOTION_CHIPS) == bma530,
          "and a KXTJ3 or a BMA530");
}

/* Any chip's sample, in mg, every sample period from `*ms` up to `until`. */
static void hold(board_io_motion_t *motion, uint32_t *ms, uint32_t until, int x, int y, int z)
{
    const int16_t milligravity[3] = {(int16_t) x, (int16_t) y, (int16_t) z};
    for (; *ms < until; *ms += BOARD_IO_MOTION_SAMPLE_MILLISECONDS) board_io_motion_feed(motion, milligravity, *ms);
}

static void test_orientation(void)
{
    board_io_motion_t motion = {0};
    uint32_t ms = 0;
    hold(&motion, &ms, 900, 0, 1000, 0);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_NONE, "no orientation before one held a second");
    hold(&motion, &ms, 1100, 0, 1000, 0);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_Y_UP, "held upright a second: upright");
    hold(&motion, &ms, 5000, 0, 700, 700);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_Y_UP, "tilted between two axes keeps the last");
    hold(&motion, &ms, 5900, -1000, 0, 0);
    hold(&motion, &ms, 6000, 0, 1000, 0);
    hold(&motion, &ms, 6900, -1000, 0, 0);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_Y_UP, "turned for less than a second, twice: unchanged");
    hold(&motion, &ms, 8000, -850, 0, 300);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_X_DOWN, "turned for a second: turned");
    hold(&motion, &ms, 9100, 0, 0, -1000);
    check(board_io_motion_facing(&motion) == BOARD_IO_MOTION_FACING_Z_DOWN, "laid on its glass: face down");

    static const struct { board_io_motion_facing_t facing; board_io_motion_orientation_t tall, wide; } NAMES[] = {
        {BOARD_IO_MOTION_FACING_Y_UP, BOARD_IO_MOTION_PORTRAIT, BOARD_IO_MOTION_LANDSCAPE},
        {BOARD_IO_MOTION_FACING_Y_DOWN, BOARD_IO_MOTION_PORTRAIT_FLIPPED, BOARD_IO_MOTION_LANDSCAPE_FLIPPED},
        {BOARD_IO_MOTION_FACING_X_DOWN, BOARD_IO_MOTION_LANDSCAPE, BOARD_IO_MOTION_PORTRAIT},
        {BOARD_IO_MOTION_FACING_X_UP, BOARD_IO_MOTION_LANDSCAPE_FLIPPED, BOARD_IO_MOTION_PORTRAIT_FLIPPED},
        {BOARD_IO_MOTION_FACING_Z_UP, BOARD_IO_MOTION_FACE_UP, BOARD_IO_MOTION_FACE_UP},
        {BOARD_IO_MOTION_FACING_Z_DOWN, BOARD_IO_MOTION_FACE_DOWN, BOARD_IO_MOTION_FACE_DOWN},
        {BOARD_IO_MOTION_FACING_NONE, BOARD_IO_MOTION_UNKNOWN, BOARD_IO_MOTION_UNKNOWN},
    };
    bool named = true;
    for (size_t index = 0; index < sizeof NAMES / sizeof NAMES[0]; index++) {
        named &= board_io_motion_orientation(NAMES[index].facing, false) == NAMES[index].tall
               && board_io_motion_orientation(NAMES[index].facing, true) == NAMES[index].wide;
    }
    check(named, "each way up has its name on a tall and on a wide screen, none before one held");
}

static void test_moving(void)
{
    board_io_motion_t motion = {0};
    uint32_t ms = 2000;
    hold(&motion, &ms, 3000, 0, 0, 1000);
    check(!board_io_motion_moving(&motion, ms), "a still panel is not moved");
    hold(&motion, &ms, 3100, 0, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY + 1, 1000);
    check(board_io_motion_moving(&motion, ms), "past the threshold it is moved");
    hold(&motion, &ms, 2900 + BOARD_IO_MOTION_STILL_MILLISECONDS, 0, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY + 1, 1000);
    check(board_io_motion_moving(&motion, ms), "and stays moved for a while");
    hold(&motion, &ms, 3200 + BOARD_IO_MOTION_STILL_MILLISECONDS, 0, BOARD_IO_MOTION_THRESHOLD_MILLIGRAVITY + 1, 1000);
    check(!board_io_motion_moving(&motion, ms), "until it rested that long");
}

/* As motion_sensor_esp.c stores them: up/env carries the names the integration reads. */
static void test_env(void)
{
    char out[112];
    reading_t *moved = reading_claim(&READING_MOVED), *orientation = reading_claim(&READING_ORIENTATION);
    check(!reading_env_json(out, sizeof out), "nothing before the first sample");
    reading_store(moved, 0);
    check(reading_env_json(out, sizeof out) && !strcmp(out, "{\"moved\":false}"), "moved alone before a way up held");
    reading_store(moved, 1);
    reading_store(orientation, (int32_t) board_io_motion_orientation(BOARD_IO_MOTION_FACING_X_UP, false));
    check(reading_env_json(out, sizeof out) && !strcmp(out, "{\"moved\":true,\"orientation\":\"landscape_flipped\"}"),
          "a way up by its name");
}

int main(void)
{
    test_start();
    test_lsm6ds();
    test_qmi8658();
    test_wakes();
    test_limits();
    test_icm42670();
    test_rows();
    test_declared();
    test_orientation();
    test_moving();
    test_env();
    printf("%s\n", s_failures ? "FAILED" : "all passed");
    return s_failures != 0;
}
