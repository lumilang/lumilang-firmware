/* cap_i2c on the panel: the board's exposed bus is the panel's own handle (panel_ports.c, HW-58), so the
 * i2c_master driver's bus lock serialises a plugin with touch and the sensor. A device is attached per
 * transfer and removed after: nothing is held between calls. @req PLG-104 @req HW-58 */
#include <stdbool.h>

#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"

#include "cap_i2c.h"
#include "i2c_backend.h"

/* The panel's (panel/main/panel_ports.c); weak so an image without a board layer exposes nothing. */
__attribute__((weak)) void *panel_ports_i2c_bus(uint8_t index)
{
    (void) index;
    return NULL;
}

__attribute__((weak)) bool panel_ports_i2c_reserved(uint8_t index, uint8_t address)
{
    (void) index;
    (void) address;
    return true;
}

static portMUX_TYPE s_table_lock = portMUX_INITIALIZER_UNLOCKED;

static bool bus_exposed(uint8_t bus) { return panel_ports_i2c_bus(bus) != NULL; }

static int32_t error_code(esp_err_t result)
{
    switch (result) {
    case ESP_OK: return 0;
    case ESP_ERR_INVALID_RESPONSE: /* a NACK in a transaction */
    case ESP_ERR_NOT_FOUND: return CAP_I2C_ERR_NACK;   /* a NACK to a probe */
    case ESP_ERR_TIMEOUT: return CAP_I2C_ERR_TIMEOUT;
    default: return CAP_I2C_ERR_IO;
    }
}

static int32_t transfer(uint8_t index, uint8_t address, const uint8_t *write, size_t write_length, uint8_t *read,
                        size_t read_length, uint32_t timeout_ms)
{
    i2c_master_bus_handle_t bus = panel_ports_i2c_bus(index);
    const i2c_device_config_t config = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address,
                                        .scl_speed_hz = 100000};
    i2c_master_dev_handle_t device = NULL;
    if (!bus || i2c_master_bus_add_device(bus, &config, &device) != ESP_OK) return CAP_I2C_ERR_IO;
    esp_err_t result = !read_length ? i2c_master_transmit(device, write, write_length, (int) timeout_ms)
                    : !write_length ? i2c_master_receive(device, read, read_length, (int) timeout_ms)
                    : i2c_master_transmit_receive(device, write, write_length, read, read_length, (int) timeout_ms);
    i2c_master_bus_rm_device(device);
    if (result == ESP_ERR_TIMEOUT) i2c_master_bus_reset(bus);   /* as board_io_i2c_note(): the next transaction starts idle */
    return error_code(result);
}

static int32_t probe(uint8_t index, uint8_t address, uint32_t timeout_ms)
{
    i2c_master_bus_handle_t bus = panel_ports_i2c_bus(index);
    return bus ? error_code(i2c_master_probe(bus, address, (int) timeout_ms)) : CAP_I2C_ERR_NO_BUS;
}

static void lock(void) { portENTER_CRITICAL(&s_table_lock); }

static void unlock(void) { portEXIT_CRITICAL(&s_table_lock); }

const cap_i2c_backend_t *cap_i2c_platform(void)
{
    static const cap_i2c_backend_t backend = {bus_exposed, panel_ports_i2c_reserved, transfer, probe, lock, unlock};
    return &backend;
}
