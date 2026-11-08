/* @req HW-172. The touch pair's lease and a part's 16-bit registers, for power_monitor_esp.c and light_sensor_esp.c. */
#include "i2c_part.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include <stdlib.h>

#include "board_io_i2c.h"
#include "esp_log.h"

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
        handle->bus = touch_sda >= 0 && touch_scl >= 0 ? board_io_i2c_lease(touch_sda, touch_scl, BOARD_IO_I2C_UNFILTERED) : NULL;
        i2c_device_config_t config = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = part->address, .scl_speed_hz = 400000 };
        if (handle->bus && i2c_master_bus_add_device(handle->bus, &config, &handle->device) == ESP_OK) return handle;
        if (handle->bus) board_io_i2c_release(handle->bus);
        free(handle);
    }
    i2c_part_warn(part->address, "no device on the touch pair, or no memory");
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

bool i2c_part_read_word(void *handle, uint8_t register_index, uint16_t *value)
{
    const i2c_part_t *part = handle;
    uint8_t bytes[2];
    if (i2c_master_transmit_receive(part->device, &register_index, 1, bytes, sizeof bytes, TIMEOUT_MS) != ESP_OK) return false;
    uint16_t wire = (uint16_t) (bytes[1] << 8 | bytes[0]);
    *value = part->low_byte_first ? wire : __builtin_bswap16(wire);
    return true;
}

bool i2c_part_write_word(void *handle, uint8_t register_index, uint16_t value)
{
    const i2c_part_t *part = handle;
    uint16_t wire = part->low_byte_first ? value : __builtin_bswap16(value);   /* the byte sent first is its low half */
    uint8_t bytes[3] = { register_index, (uint8_t) wire, (uint8_t) (wire >> 8) };
    return i2c_master_transmit(part->device, bytes, sizeof bytes, TIMEOUT_MS) == ESP_OK;
}
#endif
