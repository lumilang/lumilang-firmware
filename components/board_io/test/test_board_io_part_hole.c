/* @req HW-237. A PMIC image without the LSM6DS driver has an empty row in the chip table; a lookup steps over it.
 * cc -Wall -Wextra -Werror -DESP_PLATFORM -o test_board_io_part_hole test_board_io_part_hole.c ../board_io_part.c -I../include -Iepd_power_only */
#include "board_io_part.h"

#include <stdio.h>

int main(void)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    int failed = (board_io_part_parse("tps65185:touch:0x68:-:1600:13:11:12", entries) != 1) + (board_io_part_parse("lsm6ds:touch:0x6a:-", entries) != -1)
                 + (board_io_part_parse("unknown:touch:0x10:-", entries) != -1);
    printf("part table with a hole: 3 checks, %d failed\n", failed);
    return failed != 0;
}
