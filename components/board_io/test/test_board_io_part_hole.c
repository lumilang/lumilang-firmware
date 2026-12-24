/* @req HW-237 @req HW-260. An image with a later optional driver and without an earlier one keeps only its own rows in the chip table; a
 * lookup takes those alone. Built with -Iepd_power_only (PMIC, no LSM6DS) and -Itouch_bar_only (touch bar, neither):
 * cc -Wall -Wextra -Werror -DESP_PLATFORM -o test_board_io_part_hole test_board_io_part_hole.c ../board_io_part.c -I../include -Iepd_power_only */
#include "board_io_part.h"

#include <stdio.h>

#ifdef CONFIG_BOARD_IO_TOUCH_BAR
#define PRESENT "iqs323:touch:0x44:3:0:2:1"
#define ABSENT "tps65185:touch:0x68:-:1600:13:11:12"
#else
#define PRESENT "tps65185:touch:0x68:-:1600:13:11:12"
#define ABSENT "iqs323:touch:0x44:3:0:2:1"
#endif

int main(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int failed = (board_io_part_parse(PRESENT, entries) != 1) + (board_io_part_parse("lsm6ds:touch:0x6a:-", entries) != -1)
                 + (board_io_part_parse(ABSENT, entries) != -1) + (board_io_part_parse("unknown:touch:0x10:-", entries) != -1);
    printf("part table with a hole: 4 checks, %d failed\n", failed);
    return failed != 0;
}
