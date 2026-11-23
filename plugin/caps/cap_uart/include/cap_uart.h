#pragma once
/* Capability `uart`: a plugin opens the UART the board file exposes (HW-58) at a baud its manifest grants. Writes
 * fill the hardware FIFO and return; reads take what the driver's ring holds, so the UI task never waits on a byte.
 * The one C API: native plugins call it, cap_uart_wasm.h and cap_uart_python.c adapt it. Every call answers a count
 * or a negative CAP_UART_ERR_*; none asserts. Any task. @req PLG-105 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_UART_BAUD_MIN          1200u
#define CAP_UART_BAUD_MAX        921600u
#define CAP_UART_RX_RING_MIN        256u   /* above the 128-byte hardware FIFO, as the driver requires */
#define CAP_UART_RX_RING_MAX       2048u   /* allocated by the driver at open, freed at close */
#define CAP_UART_WRITE_MAX          128u   /* bytes per write call */
#define CAP_UART_READ_MAX           256u   /* bytes per read call */
#define CAP_UART_TIMEOUT_MAX_MS      25u   /* a write's or read's wait is clamped to 0..this */
#define CAP_UART_HANDLES_MAX          2u
#define CAP_UART_OWNER_BYTES         32u

enum {
    CAP_UART_ERR_ARGUMENT = -1,   /* NULL, a format outside 5..8 data bits, N/E/O, 1..2 stop bits */
    CAP_UART_ERR_NO_PORT  = -2,   /* the board exposes no plugin UART at that index */
    CAP_UART_ERR_DENIED   = -3,   /* not in the grant: the port, a baud over baud_max, a ring over the grant */
    CAP_UART_ERR_FULL     = -4,   /* CAP_UART_HANDLES_MAX are open */
    CAP_UART_ERR_HANDLE   = -5,   /* not an open handle */
    CAP_UART_ERR_SIZE     = -6,   /* over CAP_UART_WRITE_MAX */
    CAP_UART_ERR_BUSY     = -7,   /* the port is open already */
    CAP_UART_ERR_IO       = -8,   /* the driver refused */
};

/* What a plugin may open (manifest `hardware.uart`). */
typedef struct {
    char owner[CAP_UART_OWNER_BYTES];
    uint8_t port;
    uint32_t baud_max;
    uint16_t rx_ring;
} cap_uart_grant_t;

typedef struct {
    uint32_t baud;
    uint8_t data_bits;   /* 5..8 */
    char parity;         /* 'N', 'E' or 'O' */
    uint8_t stop_bits;   /* 1 or 2 */
} cap_uart_format_t;

/* The first grant plugc compiled into this image for `plugin_id`; NULL when its manifest declares none. */
const cap_uart_grant_t *cap_uart_grant_for(const char *plugin_id);

/* `plugin_id`'s grant on exposed port `port`; NULL when its manifest grants it none there. */
const cap_uart_grant_t *cap_uart_grant_for_port(const char *plugin_id, uint8_t port);

/* A handle (> 0) on the grant's port with a ring of the grant's rx_ring bytes, or an error. */
int32_t cap_uart_open(const cap_uart_grant_t *grant, const cap_uart_format_t *format);

/* How many of `length` bytes the FIFO took, waiting at most the clamped timeout; 0 when it is full. */
int32_t cap_uart_write(int32_t handle, const uint8_t *data, size_t length, uint32_t timeout_ms);

/* Bytes taken from the ring, at most `room` and CAP_UART_READ_MAX; 0 when it is empty after the clamped wait. */
int32_t cap_uart_read(int32_t handle, uint8_t *data, size_t room, uint32_t timeout_ms);

/* Bytes waiting in the ring. */
int32_t cap_uart_available(int32_t handle);

/* Times since open that received bytes were lost to a full ring and FIFO; a driver event queue found full counts
 * once too, since a loss behind it cannot be seen. Over-counted, never missed. */
int32_t cap_uart_dropped(int32_t handle);

int32_t cap_uart_close(int32_t handle);

/* `handle` is open and was opened under `owner`'s grant: what an adapter checks before it acts for a module or a
 * script, since a handle is a small integer another one could guess. */
bool cap_uart_owned(int32_t handle, const char *owner);

/* Every handle `owner` holds closed: a stopped plugin, module or script. The count closed. */
size_t cap_uart_close_owner(const char *owner);

/* "denied", "busy", ... for a code; "ok" for >= 0. */
const char *cap_uart_error_name(int32_t code);
