/* @req DEV-44 @req HW-260. board_io_registers.h's calls over an I2C device. */
#include "board_io_registers.h"

#include "board_io_i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

bool board_io_registers_read(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(context, &register_address, 1, data, length, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

bool board_io_registers_write(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    i2c_master_transmit_multi_buffer_info_t pieces[] = {
        {.write_buffer = &register_address, .buffer_size = 1}, {.write_buffer = data, .buffer_size = length}};
    return i2c_master_multi_buffer_transmit(context, pieces, 2, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

void board_io_registers_wait(void *context, uint32_t milliseconds)
{
    (void) context;
    vTaskDelay(pdMS_TO_TICKS(milliseconds) + 1);   /* vTaskDelay(n) may return up to a tick early */
}
