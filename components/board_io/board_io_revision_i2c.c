/* @req HW-90 @req HW-154. The revision probe's questions, asked of an i2c_master bus; the panel and the probe both pick a board's revision through it. */
#include "board_io_i2c.h"

static bool revision_answers(void *context, uint8_t address)
{
    return i2c_master_probe(context, address, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static bool revision_read(void *context, uint8_t address, uint16_t register_index, uint8_t *value)
{
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address,
                                  .scl_speed_hz = 100000};
    i2c_master_dev_handle_t handle = NULL;
    if (i2c_master_bus_add_device(context, &device, &handle) != ESP_OK) {
        return false;
    }
    uint8_t bytes[2] = {(uint8_t) (register_index >> 8), (uint8_t) register_index};
    esp_err_t result = i2c_master_transmit_receive(handle, bytes, 2, value, 1, BOARD_IO_I2C_TIMEOUT_MS);
    i2c_master_bus_rm_device(handle);
    return result == ESP_OK;
}

board_io_revision_bus_t board_io_i2c_revision_asker(i2c_master_bus_handle_t bus)
{
    return (board_io_revision_bus_t) {.answers = revision_answers, .read = revision_read, .context = bus};
}
