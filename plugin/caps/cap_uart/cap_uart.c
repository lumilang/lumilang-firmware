/* The `uart` capability's logic, platform-free: grants, formats, limits, handles. uart_backend_esp.c is the port.
 * @req PLG-105 */
#include "cap_uart.h"

#include <string.h>

#include "uart_backend.h"

/* A handle is slot | generation << 2, so a closed handle never names the slot's next owner. */
#define SLOT_BITS 2u
#define SLOT_MASK ((1u << SLOT_BITS) - 1u)

static struct {
    cap_uart_grant_t grant;
    uint8_t generation;   /* 0: free */
} s_ports[CAP_UART_HANDLES_MAX];
static uint8_t s_generation;

/* plugc's table for the set (plugin_set.c), of unstated length: a one-row stand-in would make a second row read past
 * it. A set with no grant leaves the table unresolved and links the count's 0. */
extern const cap_uart_grant_t uart_grants[] __attribute__((weak));
__attribute__((weak)) const size_t uart_grant_count;

/* `plugin_id`'s grant on `port`, or its first when `port` is negative. */
static const cap_uart_grant_t *grant_of(const char *plugin_id, int port)
{
    for (size_t index = 0; plugin_id && index < uart_grant_count; index++) {
        if (!strcmp(uart_grants[index].owner, plugin_id) && (port < 0 || uart_grants[index].port == port))
            return &uart_grants[index];
    }
    return NULL;
}

const cap_uart_grant_t *cap_uart_grant_for(const char *plugin_id) { return grant_of(plugin_id, -1); }

const cap_uart_grant_t *cap_uart_grant_for_port(const char *plugin_id, uint8_t port) { return grant_of(plugin_id, port); }

static void with_table(bool enter)
{
    const cap_uart_backend_t *backend = cap_uart_platform();
    void (*step)(void) = enter ? backend->lock : backend->unlock;
    if (step) step();
}

static bool format_valid(const cap_uart_format_t *format)
{
    return format->data_bits >= 5 && format->data_bits <= 8 && (format->stop_bits == 1 || format->stop_bits == 2) &&
           (format->parity == 'N' || format->parity == 'E' || format->parity == 'O');
}

/* The checks that need no port; 0 when the open may go on. */
static int32_t admit_open(const cap_uart_grant_t *grant, const cap_uart_format_t *format)
{
    if (!grant) return CAP_UART_ERR_DENIED;   /* the plugin's manifest grants none */
    if (!format || !grant->owner[0] || !memchr(grant->owner, '\0', sizeof grant->owner) ||
        !format_valid(format))
        return CAP_UART_ERR_ARGUMENT;
    if (format->baud < CAP_UART_BAUD_MIN || format->baud > CAP_UART_BAUD_MAX || format->baud > grant->baud_max ||
        grant->rx_ring < CAP_UART_RX_RING_MIN || grant->rx_ring > CAP_UART_RX_RING_MAX)
        return CAP_UART_ERR_DENIED;
    return cap_uart_platform()->port_exposed(grant->port) ? 0 : CAP_UART_ERR_NO_PORT;
}

/* A free slot reserved for `grant`, or FULL/BUSY; the slot is live only once the port opened. */
static int32_t claim(const cap_uart_grant_t *grant)
{
    int32_t free_slot = CAP_UART_ERR_FULL;
    with_table(true);
    for (uint32_t slot = 0; slot < CAP_UART_HANDLES_MAX; slot++) {
        if (s_ports[slot].generation && s_ports[slot].grant.port == grant->port) {
            free_slot = CAP_UART_ERR_BUSY;
            break;
        }
        if (!s_ports[slot].generation && free_slot == CAP_UART_ERR_FULL) free_slot = (int32_t) slot;
    }
    if (free_slot >= 0) {
        s_generation = (uint8_t) (s_generation % 255u + 1u);
        s_ports[free_slot].grant = *grant;
        s_ports[free_slot].generation = s_generation;
    }
    with_table(false);
    return free_slot;
}

int32_t cap_uart_open(const cap_uart_grant_t *grant, const cap_uart_format_t *format)
{
    int32_t admitted = admit_open(grant, format);
    if (admitted < 0) return admitted;
    int32_t slot = claim(grant);
    if (slot < 0) return slot;
    if (cap_uart_platform()->open(grant->port, format, grant->rx_ring) != 0) {
        with_table(true);
        s_ports[slot].generation = 0;
        with_table(false);
        return CAP_UART_ERR_IO;
    }
    return (int32_t) ((uint32_t) slot | (uint32_t) s_ports[slot].generation << SLOT_BITS);
}

/* The port behind an open handle, or HANDLE. */
static int32_t port_of(int32_t handle)
{
    uint32_t slot = (uint32_t) handle & SLOT_MASK;
    if (handle <= 0 || slot >= CAP_UART_HANDLES_MAX) return CAP_UART_ERR_HANDLE;
    int32_t port = CAP_UART_ERR_HANDLE;
    with_table(true);
    if (s_ports[slot].generation && s_ports[slot].generation == (uint32_t) handle >> SLOT_BITS)
        port = s_ports[slot].grant.port;
    with_table(false);
    return port;
}

bool cap_uart_owned(int32_t handle, const char *owner)
{
    uint32_t slot = (uint32_t) handle & SLOT_MASK;
    bool owned = false;
    if (handle <= 0 || slot >= CAP_UART_HANDLES_MAX || !owner) return false;
    with_table(true);
    owned = s_ports[slot].generation && s_ports[slot].generation == (uint32_t) handle >> SLOT_BITS &&
            !strncmp(s_ports[slot].grant.owner, owner, CAP_UART_OWNER_BYTES);
    with_table(false);
    return owned;
}

static uint32_t clamp_timeout(uint32_t timeout_ms)
{
    return timeout_ms > CAP_UART_TIMEOUT_MAX_MS ? CAP_UART_TIMEOUT_MAX_MS : timeout_ms;
}

int32_t cap_uart_write(int32_t handle, const uint8_t *data, size_t length, uint32_t timeout_ms)
{
    int32_t port = port_of(handle);
    if (port < 0) return port;
    if (!data && length) return CAP_UART_ERR_ARGUMENT;
    if (length > CAP_UART_WRITE_MAX) return CAP_UART_ERR_SIZE;
    return length ? cap_uart_platform()->write((uint8_t) port, data, length, clamp_timeout(timeout_ms)) : 0;
}

int32_t cap_uart_read(int32_t handle, uint8_t *data, size_t room, uint32_t timeout_ms)
{
    int32_t port = port_of(handle);
    if (port < 0) return port;
    if (!data && room) return CAP_UART_ERR_ARGUMENT;
    if (room > CAP_UART_READ_MAX) room = CAP_UART_READ_MAX;
    return room ? cap_uart_platform()->read((uint8_t) port, data, room, clamp_timeout(timeout_ms)) : 0;
}

int32_t cap_uart_available(int32_t handle)
{
    int32_t port = port_of(handle);
    return port < 0 ? port : cap_uart_platform()->available((uint8_t) port);
}

int32_t cap_uart_dropped(int32_t handle)
{
    int32_t port = port_of(handle);
    if (port < 0) return port;
    uint32_t dropped = cap_uart_platform()->dropped((uint8_t) port);
    return dropped > INT32_MAX ? INT32_MAX : (int32_t) dropped;
}

/* Frees `slot` when it is live and `generation` (0: any) and `owner` (NULL: any) match; its port to close, or -1. */
static int32_t release(uint32_t slot, uint32_t generation, const char *owner)
{
    int32_t port = -1;
    with_table(true);
    bool live = s_ports[slot].generation && (!generation || s_ports[slot].generation == generation);
    if (live && owner) live = !strncmp(s_ports[slot].grant.owner, owner, CAP_UART_OWNER_BYTES);
    if (live) {
        s_ports[slot].generation = 0;
        port = s_ports[slot].grant.port;
    }
    with_table(false);
    return port;
}

int32_t cap_uart_close(int32_t handle)
{
    uint32_t slot = (uint32_t) handle & SLOT_MASK;
    if (handle <= 0 || slot >= CAP_UART_HANDLES_MAX || !((uint32_t) handle >> SLOT_BITS)) return CAP_UART_ERR_HANDLE;
    int32_t port = release(slot, (uint32_t) handle >> SLOT_BITS, NULL);
    if (port < 0) return CAP_UART_ERR_HANDLE;
    cap_uart_platform()->close((uint8_t) port);
    return 0;
}

size_t cap_uart_close_owner(const char *owner)
{
    size_t closed = 0;
    for (uint32_t slot = 0; owner && slot < CAP_UART_HANDLES_MAX; slot++) {
        int32_t port = release(slot, 0, owner);
        if (port < 0) continue;
        cap_uart_platform()->close((uint8_t) port);
        closed++;
    }
    return closed;
}

const char *cap_uart_error_name(int32_t code)
{
    static const char *const names[] = {"argument", "no-port", "denied", "full", "handle", "size", "busy", "io"};
    if (code >= 0) return "ok";
    return (size_t) -code <= sizeof names / sizeof names[0] ? names[-code - 1] : "unknown";
}
