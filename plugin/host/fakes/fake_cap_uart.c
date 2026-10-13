/* @req PLG-105
 *
 * The `uart` capability's double, which is the capability over a mock port.
 *
 * @double-uses-real plugin/caps/cap_uart/cap_uart.c
 *
 * cap_uart.c runs unchanged; this is its leaf (uart_backend.h): a port whose TX loops back into an RX ring of the
 * opened size, a FIFO taking a bounded count per write, and a peer a test makes talk. Bytes past a full ring are
 * dropped and counted, as a FIFO overflow is. Blind to baud timing, framing errors and the driver's own ring.
 */
#include <stdlib.h>
#include <string.h>

#include "cap_uart.h"
#include "fakes.h"
#include "../../caps/cap_uart/uart_backend.h"

static uint8_t s_port_count = 1;
static size_t s_fifo_room = 128;
static bool s_loopback = true;
static uint8_t *s_ring;
static size_t s_ring_size, s_ring_used;
static uint32_t s_dropped, s_baud, s_last_timeout;
static int s_lock_depth;

void fake_uart_reset(void)
{
    s_port_count = 1;
    s_fifo_room = 128;
    s_loopback = true;
    s_ring_used = 0;
    s_dropped = 0;
    s_last_timeout = 0;
    s_lock_depth = 0;   /* an open port's ring is the real table's and stays, as on a panel */
}

void fake_uart_expose(uint8_t port_count, size_t fifo_room, bool loopback)
{
    s_port_count = port_count;
    s_fifo_room = fifo_room;
    s_loopback = loopback;
}

void fake_uart_inject(const uint8_t *bytes, size_t length)
{
    size_t room = s_ring ? s_ring_size - s_ring_used : 0;
    size_t kept = length < room ? length : room;
    if (kept) memcpy(s_ring + s_ring_used, bytes, kept);
    s_ring_used += kept;
    if (kept < length) s_dropped++;
}

bool fake_uart_open(void) { return s_ring != NULL; }
uint32_t fake_uart_baud(void) { return s_baud; }
uint32_t fake_uart_last_timeout(void) { return s_last_timeout; }
int fake_uart_lock_depth(void) { return s_lock_depth; }

static bool port_exposed(uint8_t port) { return port < s_port_count; }

static int32_t open_port(uint8_t port, const cap_uart_format_t *format, size_t rx_ring)
{
    if (!port_exposed(port) || s_ring || !(s_ring = malloc(rx_ring))) return CAP_UART_ERR_IO;
    s_ring_size = rx_ring;
    s_ring_used = 0;
    s_dropped = 0;
    s_baud = format->baud;
    return 0;
}

static int32_t write_port(uint8_t port, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    (void) port;
    s_last_timeout = timeout_ms;
    size_t taken = length < s_fifo_room ? length : s_fifo_room;
    if (s_loopback) fake_uart_inject(data, taken);
    return (int32_t) taken;
}

static int32_t read_port(uint8_t port, uint8_t *data, size_t room, uint32_t timeout_ms)
{
    (void) port;
    s_last_timeout = timeout_ms;
    size_t got = room < s_ring_used ? room : s_ring_used;
    memcpy(data, s_ring, got);
    memmove(s_ring, s_ring + got, s_ring_used - got);
    s_ring_used -= got;
    return (int32_t) got;
}

static int32_t available(uint8_t port)
{
    (void) port;
    return (int32_t) s_ring_used;
}

static uint32_t dropped(uint8_t port)
{
    (void) port;
    return s_dropped;
}

static void close_port(uint8_t port)
{
    (void) port;
    free(s_ring);
    s_ring = NULL;
    s_ring_size = s_ring_used = 0;
}

static void lock(void) { s_lock_depth++; }
static void unlock(void) { s_lock_depth--; }

const cap_uart_backend_t *cap_uart_platform(void)
{
    static const cap_uart_backend_t backend = {port_exposed, open_port, write_port, read_port, available, dropped,
                                               close_port, lock, unlock};
    return &backend;
}
