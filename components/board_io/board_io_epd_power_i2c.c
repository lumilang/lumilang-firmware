/* @req HW-237. board_io_epd_power.c over the PMIC's I2C device and the expander that carries its lines. */
#include "board_io_epd_power.h"

#include "board_io_i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

_Static_assert(BOARD_IO_PART_VALUES > BOARD_IO_EPD_POWER_PIN_VCOM_CTRL, "the part holds the PMIC's four values");
_Static_assert(BOARD_IO_EPD_POWER_PIN_PWRUP - BOARD_IO_EPD_POWER_PIN_WAKEUP == BOARD_IO_EPD_POWER_PWRUP
                   && BOARD_IO_EPD_POWER_PIN_VCOM_CTRL - BOARD_IO_EPD_POWER_PIN_WAKEUP == BOARD_IO_EPD_POWER_VCOM_CTRL,
               "the part's pins sit in board_io_epd_power_line_t order");

typedef struct {
    i2c_master_dev_handle_t    device;
    board_io_expander_handle_t expander;
    const int32_t             *pins;   /* the part's expander pins, in board_io_epd_power_line_t order */
} port_t;

static bool set_line(void *context, board_io_epd_power_line_t line, bool high)
{
    const port_t *port = context;
    return board_io_expander_set(port->expander, (int) port->pins[line], high) == ESP_OK;
}

static bool write_registers(void *context, uint8_t register_address, const uint8_t *data, int length)
{
    const port_t *port = context;
    i2c_master_transmit_multi_buffer_info_t pieces[] = {
        {.write_buffer = &register_address, .buffer_size = 1}, {.write_buffer = (uint8_t *) data, .buffer_size = (size_t) length}};
    return i2c_master_multi_buffer_transmit(port->device, pieces, 2, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static bool read_register(void *context, uint8_t register_address, uint8_t *value)
{
    const port_t *port = context;
    return i2c_master_transmit_receive(port->device, &register_address, 1, value, 1, BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK;
}

static void wait_milliseconds(void *context, int milliseconds)
{
    (void) context;
    vTaskDelay((milliseconds * configTICK_RATE_HZ + 999) / 1000 + 1);   /* rounded up, plus the tick vTaskDelay(n) may return early */
}

board_io_epd_power_result_t board_io_epd_power_set(const board_io_part_t *part, i2c_master_bus_handle_t bus,
                                                   board_io_expander_handle_t expander, bool on)
{
    port_t port = {.expander = expander, .pins = &part->values[BOARD_IO_EPD_POWER_PIN_WAKEUP]};
    i2c_device_config_t config = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = part->address, .scl_speed_hz = 400000};
    if (!bus || !expander || i2c_master_bus_add_device(bus, &config, &port.device) != ESP_OK) {
        ESP_LOGW("epd_power", "0x%02x: no bus or expander for the panel supply", part->address);
        return BOARD_IO_EPD_POWER_REFUSED;
    }
    const board_io_epd_power_io_t io = {&port, set_line, write_registers, read_register, wait_milliseconds};
    board_io_epd_power_result_t result = BOARD_IO_EPD_POWER_ON;
    if (on) {
        result = board_io_epd_power_up(&io, (int) part->values[BOARD_IO_EPD_POWER_VCOM_MILLIVOLTS]);
    } else {
        board_io_epd_power_down(&io);
    }
    i2c_master_bus_rm_device(port.device);
    if (result != BOARD_IO_EPD_POWER_ON) {
        ESP_LOGW("epd_power", "0x%02x: panel supply %s, powered down", part->address,
                 result == BOARD_IO_EPD_POWER_NOT_GOOD ? "not good in time" : "refused");
    }
    return result;
}

esp_err_t board_io_epd_power_hook(void *context, bool on)
{
    const board_io_epd_power_hook_t *hook = context;
    return board_io_epd_power_set(&hook->part, hook->bus, hook->expander, on) == BOARD_IO_EPD_POWER_ON ? ESP_OK : ESP_FAIL;
}
