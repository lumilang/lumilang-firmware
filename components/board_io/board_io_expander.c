/* @req HW-67. CH422G (own: its only registry driver, duruofu/ch422, does not build on ESP-IDF 6, which split
 * the I2C driver out of `driver`), TCA9554 and XL9535 (espressif/esp_io_expander_tca9554 and _tca95xx_16bit,
 * Apache-2.0; the XL9535 has the TCA9535 register map) and PI4IOE5V6408 (own, for its identity read and its
 * pull-up release) and the register-bank chips of board_io_expander_map.c (AW9523B) behind one set-a-pin call. */
#include <stdlib.h>

#include "board_io_expander.h"
#include "board_io_expander_map.h"
#include "board_io_i2c.h"
#include "esp_check.h"
#include "esp_io_expander_tca9554.h"
#include "esp_io_expander_tca95xx_16bit.h"

static const char *TAG = "expander";

/* The CH422G takes a command per I2C address: 0x24 its system byte, 0x38 the IO0-IO7 output byte. */
#define CH422G_SYSTEM      0x24
#define CH422G_OUTPUT      0x38
#define CH422G_IO_OUTPUTS  0x01   /* system bit: IO0-IO7 drive, rather than read */

/* PI4IOE5V6408 registers (Diodes DS40583 rev 3-5, table 2): a 1 in DIRECTION is an output, a 1 in HIGH_Z
 * floats it, PULL_SELECT 1 is a pull-up; at power-on every pin is an input on its pull-down. */
enum { PI4IOE_DIRECTION = 0x03, PI4IOE_OUTPUT = 0x05, PI4IOE_HIGH_Z = 0x07, PI4IOE_PULL_ENABLE = 0x0B,
       PI4IOE_PULL_SELECT = 0x0D };

struct board_io_expander_s {
    board_io_expander_kind_t kind;
    i2c_master_dev_handle_t  system, output;   /* CH422G; `output` is the PI4IOE5V6408 itself */
    uint8_t                  levels;           /* CH422G: what IO0-IO7 were last told */
    uint8_t                  registers[PI4IOE_PULL_SELECT + 1];   /* PI4IOE5V6408: each register as last told */
    uint16_t                 outputs;          /* TCA9554, XL9535: pins already turned to outputs */
    esp_io_expander_handle_t chip;             /* TCA9554, XL9535 */
    board_io_mapped_expander_t *mapped;        /* AW9523B: `output` is the chip itself */
};

static esp_err_t ch422g_write(i2c_master_dev_handle_t device, uint8_t value)
{
    return i2c_master_transmit(device, &value, 1, BOARD_IO_I2C_TIMEOUT_MS);
}

static esp_err_t ch422g_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    (void) address;   /* the CH422G answers at fixed addresses */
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

static esp_err_t register_write(board_io_expander_handle_t expander, uint8_t index, uint8_t value)
{
    uint8_t bytes[2] = {index, value};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(expander->output, bytes, 2, BOARD_IO_I2C_TIMEOUT_MS), TAG,
                        "PI4IOE5V6408 register 0x%02x", index);
    expander->registers[index] = value;
    return ESP_OK;
}

static esp_err_t register_read(board_io_expander_handle_t expander, uint8_t index)
{
    return i2c_master_transmit_receive(expander->output, &index, 1, &expander->registers[index], 1,
                                       BOARD_IO_I2C_TIMEOUT_MS);
}

/* Refused unless its id register says PI4IOE5V6408; the state it is in is read, never reset, so a warm restart
 * keeps whatever the last boot powered. */
static esp_err_t register_chip_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address,
                                  .scl_speed_hz = 400000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device, &expander->output), TAG, "PI4IOE5V6408 0x%02x", address);
    ESP_RETURN_ON_ERROR(register_read(expander, BOARD_IO_DIODES_ID_REGISTER), TAG, "PI4IOE5V6408 0x%02x id", address);
    uint8_t id = expander->registers[BOARD_IO_DIODES_ID_REGISTER];
    ESP_RETURN_ON_FALSE(board_io_diodes_identity(id), ESP_ERR_NOT_FOUND, TAG,
                        "0x%02x reads id 0x%02x, not a PI4IOE5V6408 (0xA0 in its top six bits)", address, id);
    static const uint8_t KEPT[] = {PI4IOE_DIRECTION, PI4IOE_OUTPUT, PI4IOE_HIGH_Z, PI4IOE_PULL_ENABLE, PI4IOE_PULL_SELECT};
    for (size_t index = 0; index < sizeof KEPT; index++) {
        ESP_RETURN_ON_ERROR(register_read(expander, KEPT[index]), TAG, "PI4IOE5V6408 0x%02x register", address);
    }
    return ESP_OK;
}

static esp_err_t register_bit(board_io_expander_handle_t expander, uint8_t index, int pin, bool on)
{
    uint8_t bit = (uint8_t) (1u << pin), value = on ? expander->registers[index] | bit : expander->registers[index] & ~bit;
    return value == expander->registers[index] ? ESP_OK : register_write(expander, index, value);
}

static int mapped_write(void *context, const uint8_t *bytes, size_t count)
{
    board_io_expander_handle_t expander = context;
    return i2c_master_transmit(expander->output, bytes, count, BOARD_IO_I2C_TIMEOUT_MS);
}

static int mapped_read(void *context, uint8_t register_index, uint8_t *value)
{
    board_io_expander_handle_t expander = context;
    return i2c_master_transmit_receive(expander->output, &register_index, 1, value, 1, BOARD_IO_I2C_TIMEOUT_MS);
}

static esp_err_t mapped_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    const board_io_expander_map_t *map = board_io_expander_map_of(expander->kind);   /* test_board_io.py holds every opener to a map */
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 400000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device, &expander->output), TAG, "register chip 0x%02x", address);
    expander->mapped = calloc(1, sizeof *expander->mapped);
    ESP_RETURN_ON_FALSE(expander->mapped, ESP_ERR_NO_MEM, TAG, "no memory for the register chip");
    int result = board_io_mapped_open(expander->mapped, map, (board_io_expander_wire_t) {expander, mapped_write, mapped_read});
    ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_NOT_FOUND, ESP_ERR_NOT_FOUND, TAG,
                        "0x%02x reads id 0x%02x, not the 0x%02x this chip answers", address, expander->mapped->identity_read,
                        map->identity_value);
    return (esp_err_t) result;
}

static esp_err_t tca9554_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    return esp_io_expander_new_i2c_tca9554(bus, address, &expander->chip);
}

static esp_err_t xl9535_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    return esp_io_expander_new_i2c_tca95xx_16bit(bus, address, &expander->chip);
}

/* @req HW-67 @req HW-97 @req HW-150. One row per expander chip with a driver: how it opens, and the I2C address it
 * decodes besides its own, which no other part on its bus may be sent to (0 none). */
static const struct {
    board_io_expander_kind_t kind;
    esp_err_t              (*bring_up)(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander);
    uint16_t                 claims;
} EXPANDER_DRIVERS[] = {
    {BOARD_IO_EXPANDER_CH422G, ch422g_open, CH422G_OUTPUT},
    {BOARD_IO_EXPANDER_TCA9554, tca9554_open, 0},
    {BOARD_IO_EXPANDER_XL9535, xl9535_open, 0},
    {BOARD_IO_EXPANDER_PI4IOE5V6408, register_chip_open, 0},
    {BOARD_IO_EXPANDER_AW9523, mapped_open, 0},
};
#define EXPANDER_DRIVER_COUNT (sizeof EXPANDER_DRIVERS / sizeof EXPANDER_DRIVERS[0])

esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out)
{
    board_io_expander_handle_t expander = calloc(1, sizeof *expander);
    ESP_RETURN_ON_FALSE(expander, ESP_ERR_NO_MEM, TAG, "no memory for the handle");
    expander->kind = kind;
    esp_err_t error = ESP_ERR_NOT_SUPPORTED;
    for (size_t entry = 0; entry < EXPANDER_DRIVER_COUNT; entry++) {
        if (EXPANDER_DRIVERS[entry].kind == kind) {
            error = EXPANDER_DRIVERS[entry].bring_up(bus, address, expander);
            break;
        }
    }
    if (error != ESP_OK) {
        board_io_expander_close(expander);
        return error;
    }
    *out = expander;
    return ESP_OK;
}

void board_io_expander_close(board_io_expander_handle_t expander)
{
    if (!expander) {
        return;
    }
    if (expander->system) {
        i2c_master_bus_rm_device(expander->system);
    }
    if (expander->output) {
        i2c_master_bus_rm_device(expander->output);
    }
    if (expander->chip) {
        esp_io_expander_del(expander->chip);
    }
    free(expander->mapped);
    free(expander);
}

uint16_t board_io_expander_claims(board_io_expander_kind_t kind)
{
    for (size_t entry = 0; entry < EXPANDER_DRIVER_COUNT; entry++) {
        if (EXPANDER_DRIVERS[entry].kind == kind) {
            return EXPANDER_DRIVERS[entry].claims;
        }
    }
    return 0;
}

esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level)
{
    if (expander->mapped) {
        int result = board_io_mapped_set(expander->mapped, pin, level);
        ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_RANGE, ESP_ERR_INVALID_ARG, TAG, "pin %d", pin);
        return (esp_err_t) result;
    }
    if (expander->kind == BOARD_IO_EXPANDER_CH422G) {
        ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "CH422G IO%d", pin);
        uint8_t levels = level ? expander->levels | (1u << pin) : expander->levels & ~(1u << pin);
        ESP_RETURN_ON_ERROR(ch422g_write(expander->output, levels), TAG, "CH422G IO%d", pin);
        expander->levels = levels;
        return ESP_OK;
    }
    if (expander->kind == BOARD_IO_EXPANDER_PI4IOE5V6408) {
        ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "PI4IOE5V6408 P%d", pin);
        ESP_RETURN_ON_ERROR(register_bit(expander, PI4IOE_OUTPUT, pin, level), TAG, "P%d level", pin);
        ESP_RETURN_ON_ERROR(register_bit(expander, PI4IOE_HIGH_Z, pin, false), TAG, "P%d drive", pin);
        return register_bit(expander, PI4IOE_DIRECTION, pin, true);
    }
    ESP_RETURN_ON_FALSE(pin >= 0 && pin < 16, ESP_ERR_INVALID_ARG, TAG, "pin %d", pin);
    uint32_t mask = 1UL << pin;
    if (!(expander->outputs & mask)) {   /* the ST7701's bit-banged init sets thousands of levels (HW-89) */
        ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(expander->chip, mask, IO_EXPANDER_OUTPUT), TAG, "direction");
        expander->outputs |= (uint16_t) mask;
    }
    return esp_io_expander_set_level(expander->chip, mask, level);
}

esp_err_t board_io_expander_release(board_io_expander_handle_t expander, int pin)
{
    ESP_RETURN_ON_FALSE(expander->kind == BOARD_IO_EXPANDER_PI4IOE5V6408, ESP_ERR_NOT_SUPPORTED, TAG,
                        "only a PI4IOE5V6408 releases a pin to its pull-up here");
    ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "PI4IOE5V6408 P%d", pin);
    ESP_RETURN_ON_ERROR(register_bit(expander, PI4IOE_PULL_SELECT, pin, true), TAG, "P%d pull-up", pin);
    ESP_RETURN_ON_ERROR(register_bit(expander, PI4IOE_PULL_ENABLE, pin, true), TAG, "P%d pull", pin);
    return register_bit(expander, PI4IOE_DIRECTION, pin, false);
}
