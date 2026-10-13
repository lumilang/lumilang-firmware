#pragma once
/* `i2c`, as a WebAssembly module reaches it: an adapter onto cap_i2c.h and nothing else. Bytes go in through
 * cap_i2c_stage (the module's buffer, bounds-checked by WAMR) and come out through cap_i2c_take; numbers travel
 * as text ("handle address length timeout"). The grant is CAP_GRANT_ID's, which the shim's CMakeLists defines:
 * a module never names a plugin id, and a handle opened under another grant is refused as HANDLE. An open handle is
 * tracked against the app, so closing or trapping closes it.
 * Answers are cap_i2c.h's: a count, or a negative CAP_I2C_ERR_*. Header-only. @req PLG-104 */
#include <stdint.h>
#include <string.h>

#include "cap_i2c.h"
#include "cap_wasm.h"
#include "cap_wasm_numbers.h"

static uint8_t i2c_staged[CAP_I2C_TRANSFER_MAX];   /* the next transfer's write bytes */
static uint32_t i2c_staged_length;
static uint8_t i2c_reply[CAP_I2C_TRANSFER_MAX];   /* the last transfer's or scan's bytes */
static uint32_t i2c_reply_length;

static inline void cap_i2c_wasm_release(void *handle) { cap_i2c_close((int32_t) (intptr_t) handle); }

/* A handle on the plugin's granted bus. */
static inline int32_t cap_i2c_wasm_open(void)
{
    int32_t handle = cap_i2c_open(cap_i2c_grant_for(CAP_GRANT_ID));
    if (handle > 0 && cap_wasm_track(cap_wasm_current_app(), (void *) (intptr_t) handle, cap_i2c_wasm_release) != ESP_OK) {
        cap_i2c_close(handle);
        return CAP_I2C_ERR_FULL;
    }
    return handle;
}

/* "handle" as this plugin's own open handle, or the code to answer instead. */
static inline int32_t cap_i2c_wasm_handle(const char *arguments)
{
    int32_t handle;
    if (!cap_wasm_numbers(arguments, &handle, 1)) return CAP_I2C_ERR_ARGUMENT;
    return cap_i2c_owned(handle, CAP_GRANT_ID) ? handle : CAP_I2C_ERR_HANDLE;
}

/* The bytes the next transfer writes; their count, or SIZE past CAP_I2C_TRANSFER_MAX. */
static inline int32_t cap_i2c_wasm_stage(const char *bytes, uint32_t length)
{
    if (length > CAP_I2C_TRANSFER_MAX) return CAP_I2C_ERR_SIZE;
    memcpy(i2c_staged, bytes, length);
    i2c_staged_length = length;
    return (int32_t) length;
}

/* "handle address read_length timeout_ms": writes the staged bytes (consumed), then reads; take() has the reply. */
static inline int32_t cap_i2c_wasm_transfer(const char *arguments)
{
    int32_t field[4];
    uint32_t staged = i2c_staged_length;
    i2c_staged_length = 0;
    i2c_reply_length = 0;
    if (!cap_wasm_numbers(arguments, field, 4) || field[1] < 0 || field[1] > 0x7F || field[2] < 0 || field[3] < 0)
        return CAP_I2C_ERR_ARGUMENT;
    if (!cap_i2c_owned(field[0], CAP_GRANT_ID)) return CAP_I2C_ERR_HANDLE;
    int32_t moved = cap_i2c_write_read(field[0], (uint8_t) field[1], i2c_staged, staged,
                                       i2c_reply, (size_t) field[2], (uint32_t) field[3]);
    if (moved >= 0 && field[2]) i2c_reply_length = (uint32_t) moved;
    return moved;
}

/* "handle": the granted addresses that answer, as bytes take() hands back; their count. */
static inline int32_t cap_i2c_wasm_scan(const char *arguments)
{
    int32_t handle = cap_i2c_wasm_handle(arguments);
    i2c_reply_length = 0;
    if (handle < 0) return handle;
    int32_t found = cap_i2c_scan(handle, i2c_reply, sizeof i2c_reply);
    if (found > 0) i2c_reply_length = (uint32_t) found;
    return found;
}

/* The last reply's bytes, at most `room`; how many. */
static inline int32_t cap_i2c_wasm_take(char *out, uint32_t room)
{
    uint32_t length = i2c_reply_length < room ? i2c_reply_length : room;
    memcpy(out, i2c_reply, length);
    return (int32_t) length;
}

static inline int32_t cap_i2c_wasm_close(const char *arguments)
{
    int32_t handle = cap_i2c_wasm_handle(arguments);
    if (handle < 0) return handle;
    int32_t closed = cap_i2c_close(handle);
    if (closed == 0) cap_wasm_untrack(cap_wasm_current_app(), (void *) (intptr_t) handle);
    return closed;
}

/* The entries a shim adds to its table to grant a module `i2c`. */
#define CAP_I2C_WASM_HOSTS                                                       \
    { "cap_i2c_open",     CAP_WASM_HOST_I,   (void *) cap_i2c_wasm_open },     \
    { "cap_i2c_stage",    CAP_WASM_HOST_BUF, (void *) cap_i2c_wasm_stage },    \
    { "cap_i2c_transfer", CAP_WASM_HOST_SI,  (void *) cap_i2c_wasm_transfer }, \
    { "cap_i2c_scan",     CAP_WASM_HOST_SI,  (void *) cap_i2c_wasm_scan },     \
    { "cap_i2c_take",     CAP_WASM_HOST_BUF, (void *) cap_i2c_wasm_take },     \
    { "cap_i2c_close",    CAP_WASM_HOST_SI,  (void *) cap_i2c_wasm_close }
