/* @req DEV-44. board_io_motion.c over an I2C device, with Bosch's configuration (BSD-3-Clause, deps/bmi270.json) for the BMI270. */
#include "board_io_motion.h"

#include "board_io_i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_BOARD_IO_MOTION_BMI270
static const uint8_t CONFIGURATION[] = {
#include "bmi270_configuration.inc"   /* CMakeLists.txt writes it from the pinned source */
};
_Static_assert(sizeof CONFIGURATION == BOARD_IO_MOTION_CONFIGURATION_BYTES, "all of bmi270_maximum_fifo_config_file");
#endif

static bool read_registers(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(context, &register_address, 1, data, length, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static bool write_registers(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    i2c_master_transmit_multi_buffer_info_t pieces[] = {
        {.write_buffer = &register_address, .buffer_size = 1}, {.write_buffer = data, .buffer_size = length}};
    return i2c_master_multi_buffer_transmit(context, pieces, 2, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static void wait_milliseconds(void *context, uint32_t milliseconds)
{
    (void) context;
    vTaskDelay(pdMS_TO_TICKS(milliseconds) + 1);   /* vTaskDelay(n) may return up to a tick early */
}

#if CONFIG_BOARD_IO_MOTION_BMI270
bool board_io_motion_open(board_io_motion_t *motion, i2c_master_dev_handle_t device)
{
    const board_io_motion_io_t io = {device, read_registers, write_registers, wait_milliseconds};
    return board_io_motion_start(motion, &io, CONFIGURATION);
}
#endif

#if CONFIG_BOARD_IO_MOTION_LSM6DS
bool board_io_motion_lsm6ds_open(board_io_motion_t *motion, i2c_master_dev_handle_t device)
{
    const board_io_motion_io_t io = {device, read_registers, write_registers, wait_milliseconds};
    return board_io_motion_lsm6ds_start(motion, &io);
}
#endif
