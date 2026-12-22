/* @req HW-237. board_io_epd_power.h's order. A wrong order or a stray VCOM2 bit can harm the glass or rewrite the PMIC's stored VCOM,
 * so the test replays every call (test/test_board_io_epd_power.c). */
#include "board_io_epd_power.h"

enum { REGISTER_ENABLE = 0x01, REGISTER_VCOM1 = 0x03, REGISTER_POWER_GOOD = 0x0F };
enum {
    ENABLE_ALL_RAILS = 0x3F,   /* V3P3, VCOM, VDDH, VPOS, VEE and VNEG on; ACTIVE and STANDBY left to the PWRUP pin */
    POWER_GOOD_ALL = 0xFA,     /* VB, VDDH, VN, VPOS, VEE and VNEG in regulation */
    WAKE_MILLISECONDS = 3,     /* the lines settle before the first read */
    POLL_MILLISECONDS = 10,    /* a tick at 100 Hz: the time limit stretches at most twofold there */
    DOWN_MILLISECONDS = 1,     /* PWRUP's fall reaches the chip before WAKEUP's */
};

static bool all_good(const board_io_epd_power_io_t *io)
{
    for (int waited = 0;; waited += POLL_MILLISECONDS) {
        uint8_t good = 0;
        if (io->read(io->context, REGISTER_POWER_GOOD, &good) && (good & POWER_GOOD_ALL) == POWER_GOOD_ALL) {
            return true;
        }
        if (waited >= BOARD_IO_EPD_POWER_GOOD_MILLISECONDS) {
            return false;
        }
        io->wait(io->context, POLL_MILLISECONDS);
    }
}

board_io_epd_power_result_t board_io_epd_power_up(const board_io_epd_power_io_t *io, int vcom_millivolts)
{
    bool stored = vcom_millivolts == BOARD_IO_EPD_POWER_VCOM_STORED;
    if (!stored && (vcom_millivolts < 0 || vcom_millivolts > BOARD_IO_EPD_POWER_VCOM_MAX || vcom_millivolts % 10)) {
        return BOARD_IO_EPD_POWER_REFUSED;
    }
    int steps = vcom_millivolts / 10;
    const uint8_t enable = ENABLE_ALL_RAILS, vcom[2] = {(uint8_t) steps, (uint8_t) (steps >> 8)};   /* VCOM2: bit 0 only */
    board_io_epd_power_result_t result = BOARD_IO_EPD_POWER_REFUSED;
    if (io->line(io->context, BOARD_IO_EPD_POWER_WAKEUP, true) && io->line(io->context, BOARD_IO_EPD_POWER_PWRUP, true)
        && io->line(io->context, BOARD_IO_EPD_POWER_VCOM_CTRL, true)) {
        io->wait(io->context, WAKE_MILLISECONDS);
        result = !all_good(io) ? BOARD_IO_EPD_POWER_NOT_GOOD
                 : !io->write(io->context, REGISTER_ENABLE, &enable, 1) || (!stored && !io->write(io->context, REGISTER_VCOM1, vcom, 2))
                     ? BOARD_IO_EPD_POWER_REFUSED
                 : all_good(io) ? BOARD_IO_EPD_POWER_ON
                                : BOARD_IO_EPD_POWER_NOT_GOOD;
    }
    if (result != BOARD_IO_EPD_POWER_ON) {
        board_io_epd_power_down(io);
    }
    return result;
}

void board_io_epd_power_down(const board_io_epd_power_io_t *io)
{
    io->line(io->context, BOARD_IO_EPD_POWER_PWRUP, false);
    io->line(io->context, BOARD_IO_EPD_POWER_VCOM_CTRL, false);
    io->wait(io->context, DOWN_MILLISECONDS);
    io->line(io->context, BOARD_IO_EPD_POWER_WAKEUP, false);
}
