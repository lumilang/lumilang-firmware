#pragma once
/* Capability `i2c`: a plugin reaches a device on a bus the board file exposes (HW-58), only at the addresses its
 * manifest grants. The one C API: native plugins call it, cap_i2c_wasm.h and cap_i2c_python.c adapt it.
 * Every call answers a count or a negative CAP_I2C_ERR_*; none asserts. Any task. @req PLG-104 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_I2C_ADDRESSES_MAX   8u    /* a grant's addresses */
#define CAP_I2C_TRANSFER_MAX   64u    /* bytes each way per call */
#define CAP_I2C_TIMEOUT_MAX_MS 25u    /* a transfer's wait is clamped to 1..this: the UI task may be the caller */
#define CAP_I2C_HANDLES_MAX     4u    /* open in the whole image */
#define CAP_I2C_OWNER_BYTES    32u    /* a plugin id and its NUL */

enum {
    CAP_I2C_ERR_ARGUMENT = -1,   /* NULL, an empty transfer, an address outside 0x08..0x77 */
    CAP_I2C_ERR_NO_BUS   = -2,   /* the board exposes no plugin bus at that index */
    CAP_I2C_ERR_DENIED   = -3,   /* not in the grant, or a board part holds the address */
    CAP_I2C_ERR_FULL     = -4,   /* CAP_I2C_HANDLES_MAX are open */
    CAP_I2C_ERR_HANDLE   = -5,   /* not an open handle */
    CAP_I2C_ERR_SIZE     = -6,   /* over CAP_I2C_TRANSFER_MAX, or the caller's room */
    CAP_I2C_ERR_NACK     = -7,   /* the device did not acknowledge */
    CAP_I2C_ERR_TIMEOUT  = -8,
    CAP_I2C_ERR_IO       = -9,   /* any other bus failure */
};

/* What a plugin may reach: one exposed bus index and its addresses (manifest `hardware.i2c`). */
typedef struct {
    char owner[CAP_I2C_OWNER_BYTES];
    uint8_t bus;
    uint8_t address_count;
    uint8_t addresses[CAP_I2C_ADDRESSES_MAX];
} cap_i2c_grant_t;

/* The grant plugc compiled into this image for `plugin_id`; NULL when its manifest declares none. */
const cap_i2c_grant_t *cap_i2c_grant_for(const char *plugin_id);

/* A handle (> 0) on the grant's bus, or DENIED/NO_BUS/FULL/ARGUMENT. The grant is copied. */
int32_t cap_i2c_open(const cap_i2c_grant_t *grant);

/* The granted addresses that acknowledge, written to `found`; their count. Nothing else on the bus is probed. */
int32_t cap_i2c_scan(int32_t handle, uint8_t *found, size_t room);

/* Bytes moved, or an error. write_read is one transaction with a repeated start. */
int32_t cap_i2c_write(int32_t handle, uint8_t address, const uint8_t *data, size_t length, uint32_t timeout_ms);
int32_t cap_i2c_read(int32_t handle, uint8_t address, uint8_t *data, size_t length, uint32_t timeout_ms);
int32_t cap_i2c_write_read(int32_t handle, uint8_t address, const uint8_t *data, size_t length, uint8_t *reply,
                           size_t reply_length, uint32_t timeout_ms);

int32_t cap_i2c_close(int32_t handle);

/* `handle` is open and was opened under `owner`'s grant: what an adapter checks before it acts for a module or a
 * script, since a handle is a small integer another one could guess. */
bool cap_i2c_owned(int32_t handle, const char *owner);

/* Every handle `owner` holds closed: a stopped plugin, module or script. The count closed. */
size_t cap_i2c_close_owner(const char *owner);

/* "denied", "nack", ... for a code; "ok" for >= 0. */
const char *cap_i2c_error_name(int32_t code);
