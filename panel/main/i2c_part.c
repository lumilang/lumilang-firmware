/* @req HW-172 @req DEV-67. A part's bus lease and its transfers, for the `part=` drivers' ESP halves. */
#include "i2c_part.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <stdlib.h>

#include "board_io_i2c.h"
#include "esp_log.h"
#include "sdkconfig.h"

#define TIMEOUT_MS 20

void *i2c_part_open(size_t size, const char *parts, board_io_part_chip_t chip, bool low_byte_first, int touch_sda, int touch_scl)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    const board_io_part_t *part = board_io_part_find(entries, board_io_part_parse(parts, entries), chip);
    if (!part) return NULL;
    i2c_part_t *handle = calloc(1, size);
    if (handle) {
        handle->part = *part;
        handle->low_byte_first = low_byte_first;
        int sda = part->pins[BOARD_IO_PART_SDA], scl = part->pins[BOARD_IO_PART_SCL];
        if (sda < 0) sda = touch_sda, scl = touch_scl;
        handle->bus = sda >= 0 && scl >= 0 ? board_io_i2c_lease(sda, scl, BOARD_IO_I2C_UNFILTERED) : NULL;
        i2c_device_config_t config = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = part->address, .scl_speed_hz = 400000 };
        if (handle->bus && i2c_master_bus_add_device(handle->bus, &config, &handle->device) == ESP_OK) return handle;
        if (handle->bus) board_io_i2c_release(handle->bus);
        free(handle);
    }
    i2c_part_warn(part->address, "no device on its bus, or no memory");
    return NULL;
}

void i2c_part_close(i2c_part_t *handle)
{
    i2c_master_bus_rm_device(handle->device);
    board_io_i2c_release(handle->bus);
    free(handle);
}

void i2c_part_warn(uint8_t address, const char *why)
{
    ESP_LOGW("i2c_part", "0x%02x: %s", address, why);
}

/* The chips every image takes on the line (board_io_part.c) and only some drive. */
static const uint32_t UNDRIVEN = 0
#if !CONFIG_BOARD_IO_MOTION_BMI270
    | BOARD_IO_PART_BIT(BOARD_IO_PART_BMI270)
#endif
#if !CONFIG_PANEL_POWER_INA226
    | BOARD_IO_PART_BIT(BOARD_IO_PART_INA226)
#endif
    ;

void i2c_part_warn_undriven(const char *parts)
{
    board_io_part_t entries[BOARD_IO_PART_MAX];
    for (int count = UNDRIVEN ? board_io_part_parse(parts, entries) : 0; count > 0; count--) {
        const board_io_part_t *part = &entries[count - 1];
        if (UNDRIVEN >> part->chip & 1) i2c_part_warn(part->address, "this image has no driver for this part");
    }
}

bool i2c_part_transfer(void *handle, const uint8_t *out, size_t out_size, uint8_t *in, size_t in_size)
{
    const i2c_part_t *part = handle;
    esp_err_t result = !in_size ? i2c_master_transmit(part->device, out, out_size, TIMEOUT_MS)
#if CONFIG_PANEL_SENSOR_ON_BOARD
                     : !out_size ? i2c_master_receive(part->device, in, in_size, TIMEOUT_MS)
#endif
                                 : i2c_master_transmit_receive(part->device, out, out_size, in, in_size, TIMEOUT_MS);
    return board_io_i2c_note(part->bus, result) == ESP_OK;   /* a timeout resets the shared bus, as every board_io reader does */
}

bool i2c_part_read_word(void *handle, uint8_t register_index, uint16_t *value)
{
    uint8_t bytes[2];
    if (!i2c_part_transfer(handle, &register_index, 1, bytes, sizeof bytes)) return false;
    uint16_t wire = (uint16_t) (bytes[1] << 8 | bytes[0]);
    *value = ((const i2c_part_t *) handle)->low_byte_first ? wire : __builtin_bswap16(wire);
    return true;
}

bool i2c_part_write_word(void *handle, uint8_t register_index, uint16_t value)
{
    uint16_t wire = ((const i2c_part_t *) handle)->low_byte_first ? value : __builtin_bswap16(value);   /* the byte sent first is its low half */
    uint8_t bytes[3] = { register_index, (uint8_t) wire, (uint8_t) (wire >> 8) };
    return i2c_part_transfer(handle, bytes, sizeof bytes, NULL, 0);
}

bool i2c_part_write_byte(void *handle, uint8_t register_index, uint8_t value)
{
    const uint8_t bytes[2] = { register_index, value };
    return i2c_part_transfer(handle, bytes, sizeof bytes, NULL, 0);
}
#endif
