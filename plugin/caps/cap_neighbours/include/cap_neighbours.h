#pragma once
/* Capability `neighbours`: an ARP sweep of the panel's own subnet (a /24 at widest) and a connect-and-close of eight
 * fixed ports on the hosts that answered. No target and no port can be passed. A sweep is bounded, ends by itself and
 * says why; its table is read by cursor, by its owner only. One runs at a time. Any task; no call blocks. @req NET-8 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_NEIGHBOURS_HOSTS_MAX        64u   /* hosts one sweep keeps; any more that answer are counted in `dropped` */
#define CAP_NEIGHBOURS_PORTS_COUNT       8u   /* the fixed port list: cap_neighbours_port(0..this-1) */
#define CAP_NEIGHBOURS_OWNER_BYTES      32u   /* an owner id and its NUL */
#define CAP_NEIGHBOURS_DEADLINE_MS   60000u   /* a sweep, port checks included, ends by this */
#define CAP_NEIGHBOURS_COOLDOWN_MS  300000u   /* from the end of one sweep to the start of the next */
#define CAP_NEIGHBOURS_SWEEPS_MAX        6u   /* a boot's budget */

enum {
    CAP_NEIGHBOURS_ERR_ARGUMENT        = -1,   /* NULL, an empty or over-long owner, or a cursor not at an entry */
    CAP_NEIGHBOURS_ERR_NOT_GRANTED     = -2,   /* no grant: answered by the host that runs scripts, never by the core */
    CAP_NEIGHBOURS_ERR_BUSY            = -3,   /* a sweep is running */
    CAP_NEIGHBOURS_ERR_COOLDOWN        = -4,   /* the last sweep ended less than CAP_NEIGHBOURS_COOLDOWN_MS ago: status says when */
    CAP_NEIGHBOURS_ERR_BUDGET          = -5,   /* CAP_NEIGHBOURS_SWEEPS_MAX sweeps have started since boot */
    CAP_NEIGHBOURS_ERR_NO_ADDRESS      = -6,   /* the default interface holds no usable address and mask */
    CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE = -7,   /* its prefix is shorter than /24 */
    CAP_NEIGHBOURS_ERR_NOT_ARP         = -8,   /* the default interface does no ARP */
    CAP_NEIGHBOURS_ERR_NO_MEMORY       = -9,   /* no room for the table, or for the sweep's task */
    CAP_NEIGHBOURS_ERR_DENIED          = -10,  /* another owner's sweep */
    CAP_NEIGHBOURS_ERR_SWEEP           = -11,  /* never started, or not the latest sweep */
};

typedef enum {
    CAP_NEIGHBOURS_STATE_IDLE = 0,   /* no sweep since boot */
    CAP_NEIGHBOURS_STATE_RUNNING,
    CAP_NEIGHBOURS_STATE_ENDED,      /* `end` says why; the table stays readable */
} cap_neighbours_state_t;

typedef enum {
    CAP_NEIGHBOURS_END_NONE = 0,     /* not ended */
    CAP_NEIGHBOURS_END_DONE,         /* every address asked, every kept host checked (when ports were asked for) */
    CAP_NEIGHBOURS_END_DEADLINE,     /* CAP_NEIGHBOURS_DEADLINE_MS ran out: `total - asked` addresses and `ports_unchecked` hosts were left */
    CAP_NEIGHBOURS_END_STOPPED,      /* cap_neighbours_stop(), or its owner stopped */
    CAP_NEIGHBOURS_END_LINK_LOST,    /* the interface lost its address, or it changed, or it stopped sending */
} cap_neighbours_end_t;

typedef struct {
    int32_t sweep;                   /* the id cap_neighbours_sweep_start() answered; 0 before the first */
    cap_neighbours_state_t state;
    cap_neighbours_end_t end;
    uint32_t network;                /* the subnet swept, host order: 192.168.1.0 is 0xc0a80100; 0 before the first sweep */
    uint8_t prefix;                  /* its length: 24..32 */
    bool check_ports;                /* the sweep was asked to check the fixed ports */
    uint32_t total;                  /* addresses to ask: the subnet less the network, the broadcast and the panel's own */
    uint32_t asked;                  /* ARP requests sent, one per address */
    uint32_t answered;               /* addresses that answered, whether kept or not */
    uint32_t kept;                   /* answered, and in the table: at most CAP_NEIGHBOURS_HOSTS_MAX */
    uint32_t dropped;                /* answered after the table was full: counted, never listed */
    uint32_t ports_unchecked;        /* kept hosts whose ports were not all checked, when the sweep ended before it was done */
    uint32_t elapsed_ms;
    uint32_t sweeps_left;            /* of CAP_NEIGHBOURS_SWEEPS_MAX */
    uint32_t cooldown_ms;            /* until a new sweep may start; 0 when it may */
} cap_neighbours_status_t;

/* One host that answered ARP. */
typedef struct {
    uint32_t ipv4;                   /* host order */
    uint8_t mac[6];                  /* most significant byte first, as printed. Never written to a log. */
    bool mac_locally_administered;   /* bit 1 of the first byte: a randomised or virtual address, not a vendor's */
    bool ports_checked;              /* all eight ports were tried; false while the sweep has not reached it, or ended first */
    uint8_t open_ports;              /* bit n: cap_neighbours_port(n) accepted a connection */
} cap_neighbours_entry_t;

/* Begins a sweep of the default interface's own subnet for `owner`: the sweep id (> 0), or a refusal, before any packet
 * is sent: BUSY, BUDGET, COOLDOWN, NO_ADDRESS, SUBNET_TOO_WIDE, NOT_ARP, NO_MEMORY, ARGUMENT. `check_ports` also
 * connects to each fixed port of each host that answered, one at a time, and closes: no byte is read or written.
 * A /31 or /32 has no neighbours to ask: the sweep ends done with nothing asked, and counts. Refusals do not count. */
int32_t cap_neighbours_sweep_start(bool check_ports, const char *owner);

/* Ends `sweep` now (0; also for one already ended), or SWEEP, DENIED. It ends within about half a second. */
int32_t cap_neighbours_stop(int32_t sweep, const char *owner);

/* The latest sweep's state and counters; 0, or ARGUMENT. Answers for anyone: it holds no address. */
int32_t cap_neighbours_status(cap_neighbours_status_t *out);

/* The entry at `cursor` (0 first) of the latest sweep's table, in the order the hosts answered, and 1; 0 when there
 * is none yet at that cursor; or SWEEP, DENIED (another owner's), ARGUMENT. Read again from 0 to see the ports. */
int32_t cap_neighbours_read(int32_t sweep, uint32_t cursor, cap_neighbours_entry_t *out, const char *owner);

/* Every sweep `owner` runs, stopped: a stopped plugin, module or script. How many (0..1). */
size_t cap_neighbours_release_owner(const char *owner);

/* The fixed list's port at `index`, or 0 past CAP_NEIGHBOURS_PORTS_COUNT: 80 443 631 1883 8080 8123 9100 22. */
uint16_t cap_neighbours_port(size_t index);

/* Logs a refusal made on the core's behalf (the script host's NOT_GRANTED) as the core's own are: the name and the
 * owner, the same one again within 5 s counted instead. Answers `code`. */
int32_t cap_neighbours_refuse(int32_t code, const char *owner);

/* "idle", "running", "ended"; "done", "deadline", "stopped", "link-lost", "" for none. */
const char *cap_neighbours_state_name(cap_neighbours_state_t state);
const char *cap_neighbours_end_name(cap_neighbours_end_t end);

/* "busy", "subnet-too-wide", ... for a code; "ok" for >= 0. */
const char *cap_neighbours_error_name(int32_t code);
