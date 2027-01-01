/* @req HW-260. board_io_touch_bar.c against a fake IQS323: the start sequence, a chip that is not one or does not calibrate, and the
 * zones read into keys. cc -Wall -Wextra -Werror -o test_board_io_touch_bar test_board_io_touch_bar.c ../board_io_touch_bar.c -I../include */
#include "board_io_touch_bar.h"

#include <stdio.h>
#include <string.h>

enum { STATUS = 0x10, CONTROL = 0xC0, RESET_SHOWN = 0x80, CALIBRATION_ERROR = 0x40, CALIBRATING = 0x20 };

typedef struct {
    uint16_t words[256];
    int calibration_reads;     /* reads refused while it calibrates; -1 never ends */
    bool calibration_fails, refuse_reads;
    int soft_resets, writes, waited_milliseconds;
    uint8_t last_written;      /* the first register of the last write */
} fake_chip_t;

static int failures, checks;

static void check(int condition, const char *what)
{
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static bool fake_read(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    fake_chip_t *chip = context;
    if (chip->refuse_reads) {
        return false;
    }
    if (chip->words[STATUS] & CALIBRATING) {   /* no window while it calibrates */
        if (chip->calibration_reads < 0 || chip->calibration_reads-- > 0) {
            return false;
        }
        chip->words[STATUS] &= (uint16_t) ~CALIBRATING;
        chip->words[STATUS] |= chip->calibration_fails ? CALIBRATION_ERROR : 0;
    }
    for (size_t at = 0; at < length; at++) {
        uint16_t word = chip->words[(uint8_t) (register_address + at / 2)];
        data[at] = (uint8_t) (at % 2 ? word >> 8 : word);
    }
    return true;
}

static bool fake_write(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    fake_chip_t *chip = context;
    chip->writes++;
    chip->last_written = register_address;
    for (size_t at = 0; at + 1 < length; at += 2) {
        chip->words[(uint8_t) (register_address + at / 2)] = (uint16_t) (data[at] | data[at + 1] << 8);
    }
    if (register_address == CONTROL) {
        uint16_t control = chip->words[CONTROL];
        if (control & 0x02) {
            chip->soft_resets++;
            memset(chip->words + 0x30, 0, sizeof chip->words - 0x30 * sizeof chip->words[0]);
            chip->words[STATUS] = RESET_SHOWN;
        }
        if (control & 0x01) {
            chip->words[STATUS] &= (uint16_t) ~RESET_SHOWN;
        }
        if (control & 0x04) {
            chip->words[STATUS] |= CALIBRATING;
        }
        chip->words[CONTROL] = control & 0xF0;   /* the action bits clear when done */
    }
    return true;
}

static void fake_wait(void *context, uint32_t milliseconds)
{
    ((fake_chip_t *) context)->waited_milliseconds += (int) milliseconds;
}

static void fake_init(fake_chip_t *chip, uint16_t product)
{
    memset(chip, 0, sizeof *chip);
    chip->words[0x00] = product;
    chip->calibration_reads = 3;
}

static const uint8_t CHANNELS[BOARD_IO_TOUCH_BAR_ZONES] = {0, 2, 1};   /* left, right, middle as prev, next, act */

static bool start_with(board_io_touch_bar_t *bar, fake_chip_t *chip, bool maker_settings)
{
    const board_io_registers_t io = {chip, fake_read, fake_write, fake_wait};
    return board_io_touch_bar_start(bar, &io, CHANNELS, maker_settings);
}

static bool start(board_io_touch_bar_t *bar, fake_chip_t *chip)
{
    return start_with(bar, chip, false);
}

static void test_start(void)
{
    fake_chip_t chip;
    board_io_touch_bar_t bar;
    fake_init(&chip, 1106);
    check(start(&bar, &chip), "a running IQS323-001 starts");
    check(chip.soft_resets == 1 && chip.waited_milliseconds >= BOARD_IO_TOUCH_BAR_RESET_MILLISECONDS, "a chip showing no reset is reset first");
    check((chip.words[0xD3] & 0xFF) == 0x02, "only touch events open a window");
    check(chip.words[CONTROL] == 0x90 && chip.last_written == CONTROL, "event mode in low power is the last write");
    check(!(chip.words[STATUS] & (RESET_SHOWN | CALIBRATING)), "the reset is acknowledged and calibration ended");
    check(bar.held == 0, "nothing is held after the start");

    fake_init(&chip, 1106);
    check(start_with(&bar, &chip, true), "the TRMNL X's settings start the bar");
    check(chip.words[0x62] == 0x001B && chip.words[0x72] == 0x001A && chip.words[0x82] == 0x001A, "each channel's touch threshold is set");
    check((chip.words[0xD3] & 0xFF) == 0x02 && chip.words[CONTROL] == 0x90 && chip.last_written == CONTROL, "and it ends as the other start does");

    fake_init(&chip, 1462);
    chip.words[STATUS] = RESET_SHOWN;
    check(start(&bar, &chip) && chip.soft_resets == 0, "an IQS323-A01 just powered on starts without a second reset");
}

static void test_refused(void)
{
    fake_chip_t chip;
    board_io_touch_bar_t bar;
    fake_init(&chip, 1105);
    check(!start(&bar, &chip) && chip.writes == 0, "another product number is not written to");
    fake_init(&chip, 1106);
    chip.refuse_reads = true;
    check(!start(&bar, &chip) && chip.writes == 0, "a chip that does not answer is not started");
    fake_init(&chip, 1106);
    chip.calibration_reads = -1;
    check(!start(&bar, &chip) && chip.waited_milliseconds >= BOARD_IO_TOUCH_BAR_CALIBRATION_MILLISECONDS
              && chip.waited_milliseconds < BOARD_IO_TOUCH_BAR_RESET_MILLISECONDS + BOARD_IO_TOUCH_BAR_CALIBRATION_MILLISECONDS + 20,
          "a calibration that never ends gives up after its limit");
    check(!(chip.words[CONTROL] & 0x80), "and the chip is not put in event mode");
    fake_init(&chip, 1106);
    chip.calibration_fails = true;
    check(!start(&bar, &chip), "a calibration error is not a started bar");
}

static void test_zones(void)
{
    fake_chip_t chip;
    board_io_touch_bar_t bar;
    fake_init(&chip, 1106);
    check(start(&bar, &chip), "started for the zones");
    chip.words[STATUS] = 1u << 13 | 1u << 12;   /* channel 2 in touch and prox */
    check(board_io_touch_bar_update(&bar) && bar.held == 0x02, "channel 2 is key 1 (next)");
    chip.words[STATUS] = 1u << 11 | 1u << 9;   /* channels 1 and 0 */
    check(board_io_touch_bar_update(&bar) && bar.held == 0x05, "channel 1 is key 2 (act), channel 0 key 0 (prev)");
    chip.words[STATUS] = 1u << 10 | 1u << 8;   /* prox only: a hand near is no touch */
    check(board_io_touch_bar_update(&bar) && bar.held == 0, "proximity alone holds no key");
    chip.words[STATUS] = 1u << 9;
    board_io_touch_bar_update(&bar);
    chip.words[STATUS] = RESET_SHOWN | 1u << 9;
    check(!board_io_touch_bar_update(&bar) && bar.held == 0, "a chip that reset lost its settings: no key, start again");
    chip.words[STATUS] = 1u << 9;
    board_io_touch_bar_update(&bar);
    chip.refuse_reads = true;
    check(!board_io_touch_bar_update(&bar) && bar.held == 0, "a failed read releases every key");
}

int main(void)
{
    test_start();
    test_refused();
    test_zones();
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
