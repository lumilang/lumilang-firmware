/* @req HW-67. CH422G (own: its only registry driver, duruofu/ch422, does not build on ESP-IDF 6, which split
 * the I2C driver out of `driver`), TCA9554 and XL9535 (espressif/esp_io_expander_tca9554 and _tca95xx_16bit,
 * Apache-2.0; the XL9535 has the TCA9535 register map) behind one set-a-pin call. */
#include <stdlib.h>

#include "board_io_expander.h"
#include "board_io_i2c.h"
#include "esp_check.h"
#include "esp_io_expander_tca9554.h"
#include "esp_io_expander_tca95xx_16bit.h"

static const char *TAG = "expander";

/* The CH422G takes a command per I2C address: 0x24 its system byte, 0x38 the IO0-IO7 output byte. */
#define CH422G_SYSTEM      0x24
#define CH422G_OUTPUT      0x38
#define CH422G_IO_OUTPUTS  0x01   /* system bit: IO0-IO7 drive, rather than read */

struct board_io_expander_s {
    board_io_expander_kind_t kind;
    i2c_master_dev_handle_t  system, output;   /* CH422G */
    uint8_t                  levels;           /* CH422G: what IO0-IO7 were last told */
    esp_io_expander_handle_t chip;             /* TCA9554, XL9535 */
};

static esp_err_t ch422g_write(i2c_master_dev_handle_t device, uint8_t value)
{
    return i2c_master_transmit(device, &value, 1, BOARD_IO_I2C_TIMEOUT_MS);
}

static esp_err_t ch422g_open(i2c_master_bus_handle_t bus, board_io_expander_handle_t expander)
{
    i2c_device_config_t system = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = CH422G_SYSTEM,
                                  .scl_speed_hz = 100000};
    i2c_device_config_t output = system;
    output.device_address = CH422G_OUTPUT;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &system, &expander->system), TAG, "CH422G system");
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &output, &expander->output), TAG, "CH422G output");
    /* Every IO high until a role is set: the level duruofu/ch422 and Waveshare's examples start from. */
    expander->levels = 0xFF;
    return ch422g_write(expander->system, CH422G_IO_OUTPUTS);
}

esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out)
{
    board_io_expander_handle_t expander = calloc(1, sizeof *expander);
    ESP_RETURN_ON_FALSE(expander, ESP_ERR_NO_MEM, TAG, "no memory for the handle");
    expander->kind = kind;
    esp_err_t error = ESP_ERR_NOT_SUPPORTED;
    switch (kind) {
        case BOARD_IO_EXPANDER_CH422G:   /* answers at fixed addresses; `address` is not one of its choices */
            error = ch422g_open(bus, expander);
            break;
        case BOARD_IO_EXPANDER_TCA9554:
            error = esp_io_expander_new_i2c_tca9554(bus, address, &expander->chip);
            break;
        case BOARD_IO_EXPANDER_XL9535:
            error = esp_io_expander_new_i2c_tca95xx_16bit(bus, address, &expander->chip);
            break;
        default:
            break;
    }
    if (error != ESP_OK) {
        if (expander->system) {
            i2c_master_bus_rm_device(expander->system);
        }
        if (expander->output) {
            i2c_master_bus_rm_device(expander->output);
        }
        free(expander);
        return error;
    }
    *out = expander;
    return ESP_OK;
}

uint16_t board_io_expander_claims(board_io_expander_kind_t kind)
{
    return kind == BOARD_IO_EXPANDER_CH422G ? CH422G_OUTPUT : 0;
}

esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level)
{
    if (expander->kind == BOARD_IO_EXPANDER_CH422G) {
        ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "CH422G IO%d", pin);
        uint8_t levels = level ? expander->levels | (1u << pin) : expander->levels & ~(1u << pin);
        ESP_RETURN_ON_ERROR(ch422g_write(expander->output, levels), TAG, "CH422G IO%d", pin);
        expander->levels = levels;
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(pin >= 0 && pin < 16, ESP_ERR_INVALID_ARG, TAG, "pin %d", pin);
    uint32_t mask = 1UL << pin;
    ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(expander->chip, mask, IO_EXPANDER_OUTPUT), TAG, "direction");
    return esp_io_expander_set_level(expander->chip, mask, level);
}
