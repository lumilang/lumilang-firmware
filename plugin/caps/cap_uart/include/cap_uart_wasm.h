#pragma once
/* `uart`, as a WebAssembly module reaches it: an adapter onto cap_uart.h and nothing else. A module never waits:
 * send passes the FIFO what fits and poll takes what the ring holds, both with no timeout. Bytes go out through
 * cap_uart_stage and come in through cap_uart_take; numbers travel as text. The grant is CAP_GRANT_ID's (the shim's
 * CMakeLists), and a handle opened under another grant is refused as HANDLE; an open handle is tracked against the
 * app, so closing or trapping closes the port. Header-only.
 * @req PLG-105 */
#include <stdint.h>
#include <string.h>

#include "cap_uart.h"
#include "cap_wasm.h"
#include "cap_wasm_numbers.h"

static uint8_t uart_staged[CAP_UART_WRITE_MAX];   /* the next send's bytes */
static uint32_t uart_staged_length;
static uint8_t uart_received[CAP_UART_READ_MAX];   /* the last poll's bytes */
static uint32_t uart_received_length;

static inline void cap_uart_wasm_release(void *handle) { cap_uart_close((int32_t) (intptr_t) handle); }

/* "baud data_bits parity stop_bits [port]" as numbers in range, parity 0 none, 1 even, 2 odd; the port is -1 when absent. */
static inline bool cap_uart_wasm_fields(const char *arguments, int32_t field[5])
{
    if (!cap_wasm_numbers(arguments, field, 5)) {
        field[4] = -1;   /* four numbers: no port named */
        if (!cap_wasm_numbers(arguments, field, 4)) return false;
    }
    return field[0] >= 0 && field[1] >= 0 && field[1] <= 8 && field[2] >= 0 && field[2] <= 2 && field[3] >= 0 &&
           field[3] <= 2 && field[4] >= -1 && field[4] <= 255;
}

/* A handle on the plugin's grant on the given port, or its first grant without one. */
static inline int32_t cap_uart_wasm_open(const char *arguments)
{
    int32_t field[5];
    if (!cap_uart_wasm_fields(arguments, field)) return CAP_UART_ERR_ARGUMENT;
    const cap_uart_format_t format = {(uint32_t) field[0], (uint8_t) field[1], "NEO"[field[2]], (uint8_t) field[3]};
    const cap_uart_grant_t *grant =
        field[4] < 0 ? cap_uart_grant_for(CAP_GRANT_ID) : cap_uart_grant_for_port(CAP_GRANT_ID, (uint8_t) field[4]);
    int32_t handle = cap_uart_open(grant, &format);
    if (handle > 0 && cap_wasm_track(cap_wasm_current_app(), (void *) (intptr_t) handle, cap_uart_wasm_release) != ESP_OK) {
        cap_uart_close(handle);
        return CAP_UART_ERR_FULL;
    }
    return handle;
}

/* "handle" as this plugin's own open handle, or the code to answer instead. */
static inline int32_t cap_uart_wasm_handle(const char *arguments)
{
    int32_t handle;
    if (!cap_wasm_numbers(arguments, &handle, 1)) return CAP_UART_ERR_ARGUMENT;
    return cap_uart_owned(handle, CAP_GRANT_ID) ? handle : CAP_UART_ERR_HANDLE;
}

/* The bytes the next send writes; their count, or SIZE past CAP_UART_WRITE_MAX. */
static inline int32_t cap_uart_wasm_stage(const char *bytes, uint32_t length)
{
    if (length > CAP_UART_WRITE_MAX) return CAP_UART_ERR_SIZE;
    memcpy(uart_staged, bytes, length);
    uart_staged_length = length;
    return (int32_t) length;
}

/* "handle": the staged bytes to the FIFO (consumed); how many it took. */
static inline int32_t cap_uart_wasm_send(const char *arguments)
{
    int32_t handle = cap_uart_wasm_handle(arguments);
    uint32_t staged = uart_staged_length;
    uart_staged_length = 0;
    return handle < 0 ? handle : cap_uart_write(handle, uart_staged, staged, 0);
}

/* "handle": what the ring holds, up to CAP_UART_READ_MAX, for take(); how many. */
static inline int32_t cap_uart_wasm_poll(const char *arguments)
{
    int32_t handle = cap_uart_wasm_handle(arguments);
    uart_received_length = 0;
    if (handle < 0) return handle;
    int32_t got = cap_uart_read(handle, uart_received, sizeof uart_received, 0);
    if (got > 0) uart_received_length = (uint32_t) got;
    return got;
}

/* The last poll's bytes, at most `room`; how many. */
static inline int32_t cap_uart_wasm_take(char *out, uint32_t room)
{
    uint32_t length = uart_received_length < room ? uart_received_length : room;
    memcpy(out, uart_received, length);
    return (int32_t) length;
}

/* "handle": cap_uart_dropped(). */
static inline int32_t cap_uart_wasm_dropped(const char *arguments)
{
    int32_t handle = cap_uart_wasm_handle(arguments);
    return handle < 0 ? handle : cap_uart_dropped(handle);
}

static inline int32_t cap_uart_wasm_close(const char *arguments)
{
    int32_t handle = cap_uart_wasm_handle(arguments);
    if (handle < 0) return handle;
    int32_t closed = cap_uart_close(handle);
    if (closed == 0) cap_wasm_untrack(cap_wasm_current_app(), (void *) (intptr_t) handle);
    return closed;
}

/* The entries a shim adds to its table to grant a module `uart`. */
#define CAP_UART_WASM_HOSTS                                                        \
    { "cap_uart_open",    CAP_WASM_HOST_SI,  (void *) cap_uart_wasm_open },     \
    { "cap_uart_stage",   CAP_WASM_HOST_BUF, (void *) cap_uart_wasm_stage },    \
    { "cap_uart_send",    CAP_WASM_HOST_SI,  (void *) cap_uart_wasm_send },     \
    { "cap_uart_poll",    CAP_WASM_HOST_SI,  (void *) cap_uart_wasm_poll },     \
    { "cap_uart_take",    CAP_WASM_HOST_BUF, (void *) cap_uart_wasm_take },     \
    { "cap_uart_dropped", CAP_WASM_HOST_SI,  (void *) cap_uart_wasm_dropped },  \
    { "cap_uart_close",   CAP_WASM_HOST_SI,  (void *) cap_uart_wasm_close }
