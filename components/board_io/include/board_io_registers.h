/* @req DEV-44 @req HW-260. A chip's byte registers as the IDF-free part drivers reach them, and those calls over an I2C device. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *context;
    bool (*read)(void *context, uint8_t register_address, uint8_t *data, size_t length);
    bool (*write)(void *context, uint8_t register_address, const uint8_t *data, size_t length);
    void (*wait)(void *context, uint32_t milliseconds);
} board_io_registers_t;

#ifdef ESP_PLATFORM
/* The three calls with `context` an i2c_master_dev_handle_t: a register address written, then the run read or written. */
bool board_io_registers_read(void *context, uint8_t register_address, uint8_t *data, size_t length);
bool board_io_registers_write(void *context, uint8_t register_address, const uint8_t *data, size_t length);
void board_io_registers_wait(void *context, uint32_t milliseconds);
#endif
