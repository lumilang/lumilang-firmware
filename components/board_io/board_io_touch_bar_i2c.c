/* @req HW-260. board_io_touch_bar.c over an I2C device and the RDY GPIO: every transfer waits for a communication window, and asks
 * for one when none is open (datasheet 8.7 and 8.13). */
#include "board_io_touch_bar.h"

#include "board_io_i2c.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WINDOW_WAIT_MILLISECONDS 50   /* the datasheet's typical longest wait for a requested window is 45 ms */
#define WINDOW_REQUEST 0xFF

static bool window_open(const board_io_touch_bar_bus_t *bus)
{
    static const uint8_t request = WINDOW_REQUEST;
    if (board_io_touch_bar_ready(bus)) {
        return true;
    }
    i2c_master_transmit(bus->device, &request, 1, BOARD_IO_I2C_TIMEOUT_MS);   /* the chip may not answer it; the window is what counts */
    for (TickType_t waited = 0; waited <= pdMS_TO_TICKS(WINDOW_WAIT_MILLISECONDS); waited++) {
        vTaskDelay(1);
        if (board_io_touch_bar_ready(bus)) {
            return true;
        }
    }
    return false;
}

static bool read_registers(void *context, uint8_t register_address, uint8_t *data, size_t length)
{
    const board_io_touch_bar_bus_t *bus = context;
    return window_open(bus) && board_io_registers_read(bus->device, register_address, data, length);
}

static bool write_registers(void *context, uint8_t register_address, const uint8_t *data, size_t length)
{
    const board_io_touch_bar_bus_t *bus = context;
    return window_open(bus) && board_io_registers_write(bus->device, register_address, data, length);
}

bool board_io_touch_bar_ready(const board_io_touch_bar_bus_t *bus)
{
    return gpio_get_level(bus->ready_pin) == 0;
}

bool board_io_touch_bar_open(board_io_touch_bar_t *bar, board_io_touch_bar_bus_t *bus, const uint8_t channels[BOARD_IO_TOUCH_BAR_ZONES],
                             bool maker_settings)
{
    const gpio_config_t ready = {.pin_bit_mask = 1ULL << bus->ready_pin, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    const board_io_registers_t io = {bus, read_registers, write_registers, board_io_registers_wait};
    return gpio_config(&ready) == ESP_OK && board_io_touch_bar_start(bar, &io, channels, maker_settings);
}
