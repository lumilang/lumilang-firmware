#pragma once
/* Where the bus is. The device's is the panel's own bus layer (i2c_backend_esp.c); a host test supplies a mock.
 * @req PLG-104 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool (*bus_exposed)(uint8_t bus);                          /* the board file exposes this index (HW-58) */
    bool (*address_reserved)(uint8_t bus, uint8_t address);    /* a board part holds it */
    /* 0 or a CAP_I2C_ERR_*; write then read with a repeated start, either length may be 0 (not both) */
    int32_t (*transfer)(uint8_t bus, uint8_t address, const uint8_t *write, size_t write_length, uint8_t *read,
                        size_t read_length, uint32_t timeout_ms);
    int32_t (*probe)(uint8_t bus, uint8_t address, uint32_t timeout_ms);   /* 0 acknowledged, else an error */
    void (*lock)(void);     /* around the handle table only; NULL where one task calls */
    void (*unlock)(void);
} cap_i2c_backend_t;

const cap_i2c_backend_t *cap_i2c_platform(void);
