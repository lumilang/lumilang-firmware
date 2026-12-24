#pragma once
/* @req DEV-67 @req DEV-29. The sensors a `part=` value or the board file names, opened and closed; sensor_driver.h is what a chip's
 * driver sees. */
#include "board_io_part.h"

/* ESP only: opens the sensor of kind `chip` (BOARD_IO_PART_CHIPS: each this image drives) that `parts` names, else the one the board
 * file names, with the line's touch pair; nothing when neither does or the image has no driver for it. */
void sensor_attach_open(const char *parts, board_io_part_chip_t chip, int touch_sda, int touch_scl);
/* Stops it; what open took is freed at its last step. Both on the task that sets the panel up. */
void sensor_attach_close(board_io_part_chip_t chip);
/* Boot, in an image with a sensor a board carries: the board file's `parts`, kept, not copied. */
void sensor_attach_board(const char *parts);
