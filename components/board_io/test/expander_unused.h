/* @req HW-161. The driver and bus calls the expander host tests link but never act on. */
#pragma once

#include "board_io_i2c.h"
#include "esp_io_expander_tca9554.h"

esp_err_t esp_io_expander_new_i2c_tca9554(i2c_master_bus_handle_t bus, uint32_t address, esp_io_expander_handle_t *out)
{
    (void) bus, (void) address, (void) out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_io_expander_del(esp_io_expander_handle_t chip)
{
    (void) chip;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device)   // namecheck: ok ESP-IDF's name
{
    (void) device;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    (void) bus, (void) address, (void) timeout_ms;
    return ESP_ERR_NOT_FOUND;
}

const char *esp_err_to_name(esp_err_t error)
{
    return error == ESP_OK ? "ESP_OK" : "error";
}
