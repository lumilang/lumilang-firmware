/* @req PLG-105
 *
 * The `uart` capability's double, which is the capability over a mock port.
 *
 * @double-uses-real plugin/caps/cap_uart/cap_uart.c
 *
 * cap_uart.c runs unchanged; this is its leaf (uart_backend.h): up to four ports, each looping its TX back into its own
 * RX ring of the opened size, a FIFO taking a bounded count per write, and a peer a test makes talk. Bytes past a full ring are
 * dropped and counted, as a FIFO overflow is. Blind to baud timing, framing errors and the driver's own ring.
 */
#include <stdlib.h>
#include <string.h>

#include "cap_uart.h"
#include "fakes.h"
#include "../../caps/cap_uart/uart_backend.h"

#define PORTS 4   /* as many as an ESP32-P4 lends plugins (HW-58) */

typedef struct {
    uint8_t *ring;
    size_t ring_size, ring_used;
    uint32_t dropped, baud;
} port_t;

static uint8_t s_port_count = 1;
static size_t s_fifo_room = 128;
static bool s_loopback = true;
static port_t s_ports[PORTS];
static uint32_t s_last_timeout;
static int s_lock_depth;

void fake_uart_reset(void)
{
    s_port_count = 1;
    s_fifo_room = 128;
    s_loopback = true;
    for (size_t port = 0; port < PORTS; port++) {
        s_ports[port].ring_used = 0;   /* an open port's ring is the real table's and stays, as on a panel */
        s_ports[port].dropped = 0;
    }
    s_last_timeout = 0;
    s_lock_depth = 0;
}

void fake_uart_expose(uint8_t port_count, size_t fifo_room, bool loopback)
{
    s_port_count = port_count < PORTS ? port_count : PORTS;
    s_fifo_room = fifo_room;
    s_loopback = loopback;
}

void fake_uart_inject_port(uint8_t port, const uint8_t *bytes, size_t length)
{
    port_t *mock = &s_ports[port % PORTS];
    size_t room = mock->ring ? mock->ring_size - mock->ring_used : 0;
    size_t kept = length < room ? length : room;
    if (kept) memcpy(mock->ring + mock->ring_used, bytes, kept);
    mock->ring_used += kept;
    if (kept < length) mock->dropped++;
}

void fake_uart_inject(const uint8_t *bytes, size_t length) { fake_uart_inject_port(0, bytes, length); }
bool fake_uart_open_port(uint8_t port) { return s_ports[port % PORTS].ring != NULL; }
bool fake_uart_open(void) { return fake_uart_open_port(0); }
uint32_t fake_uart_baud(void) { return s_ports[0].baud; }
uint32_t fake_uart_last_timeout(void) { return s_last_timeout; }
int fake_uart_lock_depth(void) { return s_lock_depth; }

static bool port_exposed(uint8_t port) { return port < s_port_count; }

static int32_t open_port(uint8_t port, const cap_uart_format_t *format, size_t rx_ring)
{
    if (!port_exposed(port) || s_ports[port].ring || !(s_ports[port].ring = malloc(rx_ring))) return CAP_UART_ERR_IO;
    s_ports[port].ring_size = rx_ring;
    s_ports[port].ring_used = 0;
    s_ports[port].dropped = 0;
    s_ports[port].baud = format->baud;
    return 0;
}

static int32_t write_port(uint8_t port, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    s_last_timeout = timeout_ms;
    size_t taken = length < s_fifo_room ? length : s_fifo_room;
    if (s_loopback) fake_uart_inject_port(port, data, taken);
    return (int32_t) taken;
}

static int32_t read_port(uint8_t port, uint8_t *data, size_t room, uint32_t timeout_ms)
{
    port_t *mock = &s_ports[port];
    s_last_timeout = timeout_ms;
    size_t got = room < mock->ring_used ? room : mock->ring_used;
    memcpy(data, mock->ring, got);
    memmove(mock->ring, mock->ring + got, mock->ring_used - got);
    mock->ring_used -= got;
    return (int32_t) got;
}

static int32_t available(uint8_t port) { return (int32_t) s_ports[port].ring_used; }

static uint32_t dropped(uint8_t port) { return s_ports[port].dropped; }

static void close_port(uint8_t port)
{
    free(s_ports[port].ring);
    s_ports[port].ring = NULL;
    s_ports[port].ring_size = s_ports[port].ring_used = 0;
}

static void lock(void) { s_lock_depth++; }
static void unlock(void) { s_lock_depth--; }

const cap_uart_backend_t *cap_uart_platform(void)
{
    static const cap_uart_backend_t backend = {port_exposed, open_port, write_port, read_port, available, dropped,
                                               close_port, lock, unlock};
    return &backend;
}
