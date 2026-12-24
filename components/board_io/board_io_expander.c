/* @req HW-67. Every expander chip behind one set-a-pin call. Drivers: CH422G (own: the registry's duruofu/ch422 does not build on ESP-IDF 6),
 * TCA9554 and XL9535 (espressif's esp_io_expander parts, Apache-2.0), PI4IOE5V6408 (own, for its identity read and pull-up release; it serves
 * Waveshare's CH32V003 firmware too), and board_io_expander_map.c's chips: register-bank (AW9523B, MCP23017, M5IOE1, M5PM1), register-less
 * (PCF8574) and command (Elecrow's STC8H1K28 helper; Elecrow publishes only example code). */
#include <stdlib.h>

#include "board_io_expander.h"
#include "board_io_expander_map.h"
#include "board_io_i2c.h"
#include "esp_check.h"
#include "esp_io_expander_tca9554.h"
#include "esp_io_expander_tca95xx_16bit.h"

static const char *TAG = "expander";

/* The PI4IOE5V6408 powers on with every pin an input on its pull-down; its registers are board_io_expander_map.h's. */

struct board_io_expander_s {
    board_io_expander_kind_t kind;
    i2c_master_dev_handle_t  system, output;   /* CH422G; `output` is the PI4IOE5V6408 itself */
    uint8_t                  levels;           /* CH422G: what IO0-IO7 were last told */
    uint8_t                  registers[BOARD_IO_PI4IOE_PULL_SELECT_REGISTER + 1];   /* PI4IOE5V6408, CH32V003: each register as last told */
    uint16_t                 outputs;          /* TCA9554, XL9535: pins already turned to outputs */
    esp_io_expander_handle_t chip;             /* TCA9554, XL9535 */
    board_io_mapped_expander_t *mapped;        /* AW9523B, MCP23017: `output` is the chip itself */
    board_io_bare_expander_t *bare;            /* PCF8574: `output` is the chip itself */
    i2c_master_bus_handle_t  bus;              /* PCF8574 */
    uint8_t                  address;          /* PCF8574, STC8H1K28 */
#if BOARD_IO_EXPANDER_HELPER
    board_io_helper_expander_t *helper;        /* STC8H1K28: `output` is the chip itself */
#endif
};

static esp_err_t ch422g_write(i2c_master_dev_handle_t device, uint8_t value)
{
    return i2c_master_transmit(device, &value, 1, BOARD_IO_I2C_TIMEOUT_MS);
}

static esp_err_t ch422g_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    (void) address;   /* the CH422G answers at fixed addresses */
    i2c_device_config_t system = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BOARD_IO_CH422G_SYSTEM_ADDRESS,
                                  .scl_speed_hz = 100000};
    i2c_device_config_t output = system;
    output.device_address = BOARD_IO_CH422G_OUTPUT_ADDRESS;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &system, &expander->system), TAG, "CH422G system");
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &output, &expander->output), TAG, "CH422G output");
    /* Every IO high until a role is set: the level duruofu/ch422 and Waveshare's examples start from. */
    expander->levels = 0xFF;
    return ch422g_write(expander->system, BOARD_IO_CH422G_IO_OUTPUTS);
}

static esp_err_t register_write(board_io_expander_handle_t expander, uint8_t index, uint8_t value)
{
    uint8_t bytes[2] = {index, value};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(expander->output, bytes, 2, BOARD_IO_I2C_TIMEOUT_MS), TAG,
                        "register 0x%02x", index);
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
    static const uint8_t KEPT[] = {BOARD_IO_PI4IOE_DIRECTION_REGISTER, BOARD_IO_PI4IOE_OUTPUT_REGISTER, BOARD_IO_PI4IOE_HIGH_Z_REGISTER,
                                BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER, BOARD_IO_PI4IOE_PULL_SELECT_REGISTER};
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

#if BOARD_IO_CH32V003_LINKED
_Static_assert(BOARD_IO_CH32V003_INPUT_REGISTER < sizeof ((struct board_io_expander_s *) 0)->registers, "the CH32V003's registers fit the shadow");

/* Nothing reads DIRECTION or OUTPUT back, so both are written at open: every line low, then every line an output, the state the chip
 * powers on in and Waveshare's driver resets to, in the order that never drives a level left from an earlier boot. */
static esp_err_t ch32v003_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 400000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device, &expander->output), TAG, "CH32V003 0x%02x", address);
    ESP_RETURN_ON_ERROR(register_read(expander, BOARD_IO_CH32V003_INPUT_REGISTER), TAG, "CH32V003 0x%02x", address);
    ESP_RETURN_ON_ERROR(register_write(expander, BOARD_IO_CH32V003_OUTPUT_REGISTER, 0x00), TAG, "CH32V003 0x%02x", address);
    return register_write(expander, BOARD_IO_CH32V003_DIRECTION_REGISTER, 0xFF);
}
#endif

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
    int result = board_io_mapped_open(expander->mapped, map, (board_io_expander_wire_t) {.context = expander, .write = mapped_write, .read = mapped_read});
    ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_NOT_FOUND, ESP_ERR_NOT_FOUND, TAG,
                        "0x%02x reads id 0x%02x, not the 0x%02x this chip answers", address, expander->mapped->identity_read,
                        map->identity_value);
    return (esp_err_t) result;
}

#if BOARD_IO_M5_EXPANDERS
/* At the board's address, else (an M5IOE1 the board puts nowhere else) the first of its strap range that acknowledges; 100 kHz, both
 * chips' power-on rate (manuals: I2C_CFG SPD 0). */
static esp_err_t m5_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    const board_io_expander_map_t *map = board_io_expander_map_of(expander->kind);
    if (expander->kind == BOARD_IO_EXPANDER_M5IOE1 && address == BOARD_IO_M5IOE1_ADDRESS
        && i2c_master_probe(bus, address, BOARD_IO_I2C_TIMEOUT_MS) != ESP_OK) {
        for (int index = 1; board_io_m5ioe1_address(index); index++) {   /* none answering: the stated address fails below, named */
            if (i2c_master_probe(bus, board_io_m5ioe1_address(index), BOARD_IO_I2C_TIMEOUT_MS) == ESP_OK) {
                address = board_io_m5ioe1_address(index);
                break;
            }
        }
    }
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 100000};
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device, &expander->output), TAG, "M5 chip 0x%02x", address);
    expander->mapped = calloc(1, sizeof *expander->mapped);
    ESP_RETURN_ON_FALSE(expander->mapped, ESP_ERR_NO_MEM, TAG, "no memory for the M5 chip");
    int result = board_io_m5_open(expander->mapped, map, (board_io_expander_wire_t) {.context = expander, .write = mapped_write, .read = mapped_read});
    ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_NOT_FOUND, ESP_ERR_NOT_FOUND, TAG, "0x%02x is not the M5 chip the board names (read 0x%02x)",
                        address, expander->mapped->identity_read);
    return (esp_err_t) result;
}
#endif

static int bare_write(void *context, const uint8_t *bytes, size_t count)
{
    board_io_expander_handle_t expander = context;
    return i2c_master_transmit(expander->output, bytes, count, BOARD_IO_I2C_TIMEOUT_MS);
}

/* An address byte with no data after it: the port keeps what it held (TI SCPS068K 7.3.1, data is output only when a complete byte is acknowledged). */
static int bare_present(void *context)
{
    board_io_expander_handle_t expander = context;
    return i2c_master_probe(expander->bus, expander->address, BOARD_IO_I2C_TIMEOUT_MS);
}

static esp_err_t pcf8574_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 100000};
    expander->bus = bus;
    expander->address = address;
    expander->bare = calloc(1, sizeof *expander->bare);
    ESP_RETURN_ON_FALSE(expander->bare, ESP_ERR_NO_MEM, TAG, "no memory for the register-less chip");
    int result = board_io_bare_open(expander->bare, (board_io_expander_wire_t) {.context = expander, .write = bare_write, .present = bare_present});
    ESP_RETURN_ON_FALSE(!result, (esp_err_t) result, TAG, "PCF8574 0x%02x does not answer", address);
    return i2c_master_bus_add_device(bus, &device, &expander->output);   /* after the probe: the bus holds no device at this address yet */
}

#if BOARD_IO_EXPANDER_HELPER
/* 100 kHz, below the 400 kHz Elecrow's IDF Lesson03 examples drive its bus at. */
static esp_err_t helper_open(i2c_master_bus_handle_t bus, uint8_t address, board_io_expander_handle_t expander)
{
    i2c_device_config_t device = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 100000};
    expander->bus = bus;
    expander->address = address;
    expander->helper = calloc(1, sizeof *expander->helper);
    ESP_RETURN_ON_FALSE(expander->helper, ESP_ERR_NO_MEM, TAG, "no memory for the board helper");
    int result = board_io_helper_open(expander->helper, board_io_helper_commands_of(expander->kind),
                                      (board_io_expander_wire_t) {.context = expander, .write = bare_write, .present = bare_present});
    ESP_RETURN_ON_FALSE(!result, (esp_err_t) result, TAG, "STC8H1K28 0x%02x does not answer", address);
    return i2c_master_bus_add_device(bus, &device, &expander->output);
}
#endif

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
    {BOARD_IO_EXPANDER_CH422G, ch422g_open, BOARD_IO_CH422G_OUTPUT_ADDRESS},
    {BOARD_IO_EXPANDER_TCA9554, tca9554_open, 0},
    {BOARD_IO_EXPANDER_XL9535, xl9535_open, 0},
    {BOARD_IO_EXPANDER_PI4IOE5V6408, register_chip_open, 0},
    {BOARD_IO_EXPANDER_AW9523, mapped_open, 0},
    {BOARD_IO_EXPANDER_PCF8574, pcf8574_open, 0},
#if BOARD_IO_CH32V003_LINKED
    {BOARD_IO_EXPANDER_CH32V003, ch32v003_open, 0},
#endif
#if BOARD_IO_MCP23017_LINKED
    {BOARD_IO_EXPANDER_MCP23017, mapped_open, 0},
#endif
#if BOARD_IO_M5_EXPANDERS
    {BOARD_IO_EXPANDER_M5IOE1, m5_open, 0},
    {BOARD_IO_EXPANDER_M5PM1, m5_open, 0},
#endif
#if BOARD_IO_EXPANDER_HELPER
    {BOARD_IO_EXPANDER_STC8H1K28_V12, helper_open, 0},
    {BOARD_IO_EXPANDER_STC8H1K28_V13, helper_open, 0},
#endif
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
    free(expander->bare);
#if BOARD_IO_EXPANDER_HELPER
    free(expander->helper);
#endif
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
#if BOARD_IO_EXPANDER_HELPER
    if (expander->helper) {
        int result = board_io_helper_set(expander->helper, pin, level);
        ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_RANGE, ESP_ERR_INVALID_ARG, TAG, "STC8H1K28 line %d", pin);
        return (esp_err_t) result;
    }
#endif
    if (expander->bare) {
        int result = board_io_bare_set(expander->bare, pin, level);
        ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_RANGE, ESP_ERR_INVALID_ARG, TAG, "PCF8574 P%d", pin);
        return (esp_err_t) result;
    }
#if BOARD_IO_M5_EXPANDERS
    if (expander->kind == BOARD_IO_EXPANDER_M5IOE1 || expander->kind == BOARD_IO_EXPANDER_M5PM1) {
        int result = board_io_m5_set(expander->mapped, pin, level);
        ESP_RETURN_ON_FALSE(result != BOARD_IO_MAPPED_RANGE, ESP_ERR_INVALID_ARG, TAG, "M5 chip pin %d", pin);
        return (esp_err_t) result;
    }
#endif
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
#if BOARD_IO_CH32V003_LINKED
    if (expander->kind == BOARD_IO_EXPANDER_CH32V003) {
        ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "CH32V003 EXIO%d", pin);
        return register_bit(expander, BOARD_IO_CH32V003_OUTPUT_REGISTER, pin, level);
    }
#endif
    if (expander->kind == BOARD_IO_EXPANDER_PI4IOE5V6408) {
        ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "PI4IOE5V6408 P%d", pin);
        ESP_RETURN_ON_ERROR(register_bit(expander, BOARD_IO_PI4IOE_OUTPUT_REGISTER, pin, level), TAG, "P%d level", pin);
        ESP_RETURN_ON_ERROR(register_bit(expander, BOARD_IO_PI4IOE_HIGH_Z_REGISTER, pin, false), TAG, "P%d drive", pin);
        return register_bit(expander, BOARD_IO_PI4IOE_DIRECTION_REGISTER, pin, true);
    }
    ESP_RETURN_ON_FALSE(pin >= 0 && pin < 16, ESP_ERR_INVALID_ARG, TAG, "pin %d", pin);
    uint32_t mask = 1UL << pin;
    if (!(expander->outputs & mask)) {   /* the ST7701's bit-banged init sets thousands of levels (HW-89) */
#if BOARD_IO_PCAL6416_LINKED
        /* Level before direction: the driver's reset leaves every latch high, so a low pin turned to an output first would
         * pulse high (Soldered's pcalExpander writes OUTPORT before CFGPORT for this reason). */
        uint32_t latch = 0;
        ESP_RETURN_ON_ERROR(expander->chip->read_output_reg(expander->chip, &latch), TAG, "latch");
        uint32_t wanted = level ? latch | mask : latch & ~mask;
        if (wanted != latch) {
            ESP_RETURN_ON_ERROR(expander->chip->write_output_reg(expander->chip, wanted), TAG, "latch");
        }
#endif
        ESP_RETURN_ON_ERROR(esp_io_expander_set_dir(expander->chip, mask, IO_EXPANDER_OUTPUT), TAG, "direction");
        expander->outputs |= (uint16_t) mask;
    }
    return esp_io_expander_set_level(expander->chip, mask, level);
}

esp_err_t board_io_expander_release(board_io_expander_handle_t expander, int pin)
{
    if (expander->bare) {   /* a PCF8574 lets a pin go by writing it high */
        return board_io_expander_set(expander, pin, true);
    }
    ESP_RETURN_ON_FALSE(expander->kind == BOARD_IO_EXPANDER_PI4IOE5V6408, ESP_ERR_NOT_SUPPORTED, TAG,
                        "only a PI4IOE5V6408 or a PCF8574 releases a pin to its pull-up here");
    ESP_RETURN_ON_FALSE(pin >= 0 && pin < 8, ESP_ERR_INVALID_ARG, TAG, "PI4IOE5V6408 P%d", pin);
    ESP_RETURN_ON_ERROR(register_bit(expander, BOARD_IO_PI4IOE_PULL_SELECT_REGISTER, pin, true), TAG, "P%d pull-up", pin);
    ESP_RETURN_ON_ERROR(register_bit(expander, BOARD_IO_PI4IOE_PULL_ENABLE_REGISTER, pin, true), TAG, "P%d pull", pin);
    return register_bit(expander, BOARD_IO_PI4IOE_DIRECTION_REGISTER, pin, false);
}

#if BOARD_IO_EXPANDER_HELPER
esp_err_t board_io_expander_dim(board_io_expander_handle_t expander, int pin, int level)
{
    ESP_RETURN_ON_FALSE(expander->helper && pin == BOARD_IO_HELPER_BACKLIGHT_LINE, ESP_ERR_NOT_SUPPORTED, TAG, "pin %d does not dim", pin);
    return (esp_err_t) board_io_helper_dim(expander->helper, level);
}
#endif
