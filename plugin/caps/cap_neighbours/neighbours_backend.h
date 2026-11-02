#pragma once
/* Where the network is: the panel's is lwIP (neighbours_backend_lwip.c); a host test supplies a mock
 * (fake_cap_neighbours.c). cap_neighbours.c is the whole sweep and calls these from the one context `launch` runs it
 * in; only `lock` and `unlock` are also called from callers' tasks. Addresses are host order. @req NET-8 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t address;
    uint32_t mask;
    bool arp;   /* the interface resolves addresses with ARP */
} neighbours_own_t;

typedef struct {
    /* The default interface's own address, mask and ARP flag, read where the stack cannot change them under it; 0, or
     * -1 when it holds none (no interface, no link, address 0). */
    int32_t (*own)(neighbours_own_t *out);
    /* One ARP request for `address` on the default interface, nothing queued and no retry; 0 sent, -1 not (no
     * interface). */
    int32_t (*arp_ask)(uint32_t address);
    /* Whether the stack's table holds a resolved entry for `address` (1, and its hardware address), does not (0), or
     * the stack did not answer in time (-1). */
    int32_t (*arp_answer)(uint32_t address, uint8_t mac[6]);
    /* Whether `address:port` accepted a connection within `timeout_ms`; it connects and closes, reads and writes nothing. */
    bool (*port_open)(uint32_t address, uint16_t port, uint32_t timeout_ms);
    uint32_t (*now_ms)(void);
    void (*sleep_ms)(uint32_t milliseconds);
    void *(*allocate)(size_t bytes);   /* zeroed; PSRAM where the board has it */
    void (*lock)(void);                /* around the tables only; never held across a call into the stack */
    void (*unlock)(void);
    /* Arranges for `body(argument)` to run once, in a context that may block, and for that context to end when it
     * returns; 0, or -1 when it cannot. */
    int32_t (*launch)(void (*body)(void *), void *argument);
} cap_neighbours_backend_t;

const cap_neighbours_backend_t *cap_neighbours_platform(void);
