/* @req DEV-44. board_io_motion.c over an I2C device, with Bosch's configuration (BSD-3-Clause, deps/bmi270.json) for the BMI270. */
#include "board_io_motion.h"

#include "sdkconfig.h"

#if CONFIG_BOARD_IO_MOTION_BMI270
static const uint8_t CONFIGURATION[] = {
#include "bmi270_configuration.inc"   /* CMakeLists.txt writes it from the pinned source */
};
_Static_assert(sizeof CONFIGURATION == BOARD_IO_MOTION_CONFIGURATION_BYTES, "all of bmi270_maximum_fifo_config_file");
#endif

#if CONFIG_BOARD_IO_MOTION_BMI270
bool board_io_motion_open(board_io_motion_t *motion, i2c_master_dev_handle_t device)
{
    const board_io_registers_t io = {device, board_io_registers_read, board_io_registers_write, board_io_registers_wait};
    return board_io_motion_start(motion, &io, CONFIGURATION);
}
#endif

#if CONFIG_BOARD_IO_MOTION_LSM6DS
bool board_io_motion_lsm6ds_open(board_io_motion_t *motion, i2c_master_dev_handle_t device)
{
    const board_io_registers_t io = {device, board_io_registers_read, board_io_registers_write, board_io_registers_wait};
    return board_io_motion_lsm6ds_start(motion, &io);
}
#endif
