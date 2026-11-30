/* @req DEV-44. Wake on motion over a fake BMI270: the sensor's start, the idle timer it wakes through wake_poll_motion() and
 * what it never does. cc command in .github/workflows. */
#include <stdio.h>
#include <string.h>

#include "board_io_motion.h"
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
    bool refuses_configuration, silent;
} s_chip;

static board_io_motion_t s_motion;

static bool fake_read(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    (void) context;
    if (s_chip.silent) return false;
    s_chip.data_reads += register_address == 0x0C;
    memcpy(data, &s_chip.registers[register_address], length);
    return true;
}

static bool fake_write(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    (void) context;
    if (s_chip.silent) return false;
    s_chip.writes++;
    if (register_address == 0x5E) {
        s_chip.configured_bytes = length;
        memcpy(s_chip.configuration, data, length);
        return true;
    }
    memcpy(&s_chip.registers[register_address], data, length);
    if (register_address == 0x59 && data[0] == 1) {
        s_chip.registers[0x21] = s_chip.configured_bytes == BOARD_IO_MOTION_CONFIGURATION_BYTES && !s_chip.refuses_configuration;
    }
    return true;
}

static void fake_wait(void *context, uint32_t milliseconds) { (void) context; (void) milliseconds; }

static void place(int x_counts, int z_counts)
{
    const int counts[3] = {x_counts, 0, z_counts};
    for (int axis = 0; axis < 3; axis++) {
        s_chip.registers[0x0C + 2 * axis] = (uint8_t) counts[axis];
        s_chip.registers[0x0D + 2 * axis] = (uint8_t) (counts[axis] >> 8);
    }
}

static bool start_chip(bool refuses_configuration, uint8_t identity)
{
    static uint8_t configuration[BOARD_IO_MOTION_CONFIGURATION_BYTES];
    for (int index = 0; index < BOARD_IO_MOTION_CONFIGURATION_BYTES; index++) configuration[index] = (uint8_t) (index * 7);
    memset(&s_chip, 0, sizeof s_chip);
    s_chip.registers[0x00] = identity;
    s_chip.refuses_configuration = refuses_configuration;
    place(0, REST_COUNTS);
    const board_io_motion_io_t io = {NULL, fake_read, fake_write, fake_wait};
    bool started = board_io_motion_start(&s_motion, &io, configuration);
    return started && !memcmp(s_chip.configuration, configuration, sizeof configuration);
}

static bool poll(bool resting, uint32_t ms) { return board_io_motion_moved(&s_motion, resting, ms) != 0; }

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
    check(s_chip.registers[0x7D] == 0 && s_chip.registers[0x7C] == 1 && s_chip.registers[0x41] == 0, "it is left suspended, in power save, at 2 g");
    check(!start_chip(false, 0x00) && s_chip.writes == 0, "another chip at the address is written nothing");
    check(!start_chip(true, 0x24), "a chip that does not take the configuration is not started");
    s_chip.silent = true;
    check(!board_io_motion_start(&s_motion, &s_motion.io, s_chip.configuration), "a silent address is not started");
}

static void test_wakes(void)
{
    wake_t machine;
    uint32_t ms = 0;
    start_chip(false, 0x24);
    wake_init(&machine, DIM_MILLISECONDS, OFF_MILLISECONDS, ms);
    place(3000, REST_COUNTS);
    check(run(&machine, &ms, 4000) == PANEL_PRESENT_ACTIVE && s_chip.data_reads == 0 && s_chip.registers[0x7D] == 0,
          "a lit screen reads nothing and leaves the sensor suspended");
    check(run(&machine, &ms, 7000) == PANEL_PRESENT_DIM && s_chip.registers[0x7D] == 4 && s_chip.data_reads > 0, "a dim screen reads it");
    place(3000 + THRESHOLD_COUNTS, REST_COUNTS - THRESHOLD_COUNTS);
    check(run(&machine, &ms, 8000) == PANEL_PRESENT_DIM, "a change at the threshold is noise");
    place(3000 + THRESHOLD_COUNTS + 2, REST_COUNTS);
    check(run(&machine, &ms, 8300) == PANEL_PRESENT_ACTIVE && !wake_eating(&machine), "motion lights a dim screen");
    check(run(&machine, &ms, 8300 + DIM_MILLISECONDS - 400) == PANEL_PRESENT_ACTIVE && s_chip.registers[0x7D] == 0,
          "and restarts the idle timer, the sensor suspended again");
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
        wakes += board_io_motion_moved(&s_motion, true, ms) != 0;
    }
    check(wakes >= 8 && wakes <= 10, "shaking for ten seconds wakes at most once a second");
    int reads = s_chip.data_reads;
    for (uint32_t ms = 12000; ms < 12100; ms += 5) board_io_motion_moved(&s_motion, true, ms);
    check(s_chip.data_reads - reads <= 1, "the sensor is read once in a sample period however fast the passes come");

    wake_t machine;
    uint32_t ms = 0;
    wake_init(&machine, 0, OFF_MILLISECONDS, ms);
    for (; ms <= OFF_MILLISECONDS; ms += PASS_MILLISECONDS) wake_tick(&machine, ms);
    wake_poll_motion(&machine, NULL, ms);
    check(wake_state(&machine) == PANEL_PRESENT_OFF, "a panel with no motion sensor stays dark");
}

static void test_declared(void)
{
    static const char own[] = "bmi270:touch:0x69:-", others[] = "rx8130:touch:0x32:-", board_file[] = "bmi270:touch:0x68:-,rx8130:touch:0x32:-";
    check(board_io_motion_parts(own, board_file) == own, "the line's sensor is the one opened");
    check(board_io_motion_parts(others, board_file) == board_file, "a line that predates the sensor takes the board file's");
    check(!board_io_motion_parts("", board_file), "an empty stored part stays none");
    check(!board_io_motion_parts(others, others) && !board_io_motion_parts(others, "") && !board_io_motion_parts("", ""),
          "no declared sensor: nothing to open, so no bus");
}

int main(void)
{
    test_start();
    test_wakes();
    test_limits();
    test_declared();
    printf("%s\n", s_failures ? "FAILED" : "all passed");
    return s_failures != 0;
}
