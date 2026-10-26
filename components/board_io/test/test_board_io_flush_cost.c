/* @req UI-127. The join's slack per board class, and the way it moves with the bus:
 *     cc -Wall -Wextra -Werror -o test_board_io_flush_cost test_board_io_flush_cost.c ../board_io_flush_cost.c -I../include */
#include <stdio.h>

#include "board_io_flush_cost.h"

static int failures;

static void expect(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static uint32_t slack(board_io_flush_bus_t bus, board_io_cpu_t cpu, int mhz, bool overlapped)
{
    return board_io_join_slack_px(&(board_io_flush_board_t) {.bus = bus, .data_lines = 8, .cpu = cpu, .cpu_mhz = mhz,
                                                             .overlapped = overlapped});
}

int main(void)
{
    const board_io_cpu_t riscv = BOARD_IO_CPU_RISCV, xtensa = BOARD_IO_CPU_XTENSA;
    expect(slack(BOARD_IO_FLUSH_VIRTUAL, riscv, 160, false) == 1000 && slack(BOARD_IO_FLUSH_VIRTUAL, xtensa, 240, true) == 1000,
           "the QEMU bench's panel, all CPU: 1000 px a band on c3 and s3");
    expect(slack(BOARD_IO_FLUSH_SPI, riscv, 160, true) == 1038, "c3 SPI with two buffers: the wire hides behind drawing");
    expect(slack(BOARD_IO_FLUSH_SPI, xtensa, 240, true) == 975, "s3 SPI with two buffers: the wire is the slower stage");
    expect(slack(BOARD_IO_FLUSH_SPI, riscv, 160, false) == 728 && slack(BOARD_IO_FLUSH_SPI, xtensa, 240, false) == 517,
           "SPI with one buffer: each pixel is drawn, then sent");
    expect(slack(BOARD_IO_FLUSH_RGB, xtensa, 240, false) == 911 && slack(BOARD_IO_FLUSH_DSI, riscv, 360, true) == 1049,
           "an rgb framebuffer copy and a DSI copy job cost little a pixel");
    for (int mhz = 80; mhz <= 400; mhz += 80) {
        for (board_io_flush_bus_t bus = BOARD_IO_FLUSH_SPI; bus <= BOARD_IO_FLUSH_DSI; bus++) {
            if (slack(bus, riscv, mhz, false) > slack(bus, riscv, mhz, true) || slack(bus, xtensa, mhz, false) > slack(bus, xtensa, mhz, true)) {
                expect(0, "a pixel drawn then sent never buys a larger slack than one sent while drawing");
                return 1;
            }
        }
    }
    expect(slack(BOARD_IO_FLUSH_QSPI, xtensa, 240, false) > slack(BOARD_IO_FLUSH_SPI, xtensa, 240, false),
           "a faster wire (four lines) buys a larger slack than one line");
    expect(board_io_join_slack_px(&(board_io_flush_board_t) {.bus = BOARD_IO_FLUSH_I80, .data_lines = 16, .cpu = xtensa, .cpu_mhz = 240})
               > slack(BOARD_IO_FLUSH_I80, xtensa, 240, false), "sixteen i80 lines buy a larger slack than eight");
    expect(slack(BOARD_IO_FLUSH_VIRTUAL, riscv, 0, false) == 1000, "an unknown clock is read as 160 MHz");
    return failures ? 1 : 0;
}
