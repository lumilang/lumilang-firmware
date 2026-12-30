/* The `neighbours` capability's whole sweep: gates, pacing, table, deadline. It touches no stack itself: every packet
 * and every clock is neighbours_backend.h's, so a host test runs this file unchanged (fake_cap_neighbours.c). The
 * sweep has no target in it: the subnet is the interface's own address and mask, an ARP request goes to each of its
 * addresses once, and a port check goes only to a host the table holds. @req NET-8 */
#include "cap_neighbours.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "neighbours_backend.h"

static const char *TAG = "neighbours";

#define ARP_GAP_MS      50u    /* between two requests */
#define ARP_BATCH        8u    /* lwIP's table holds 10; a batch is read before the next, so no answer is recycled unread */
#define ARP_WAIT_MS    500u    /* after a batch's last request, before its answers are read */
#define PROBE_MS       400u    /* net-scan's PROBE_MS */
#define PROBE_GAP_MS    20u
#define SLICE_MS        50u    /* the longest sleep between two looks at stop and the deadline */
#define PROGRESS_STEP   64u    /* addresses between two console lines */
#define PREFIX_WIDEST   24     /* a shorter prefix is refused */

static const uint16_t PORTS[CAP_NEIGHBOURS_PORTS_COUNT] = {80, 443, 631, 1883, 8080, 8123, 9100, 22};

/* The console strip belongs to the core; a set without one still links. cap_control.c holds the same fallback. */
__attribute__((weak)) void net_console_log(const char *format, ...) { (void) format; }   // namecheck: ok the core's own symbol

typedef struct {
    int32_t sweep;
    int32_t last_id;
    cap_neighbours_state_t state;
    cap_neighbours_end_t end;
    bool starting;       /* a start holds the slot between its checks and its launch */
    char starting_owner[CAP_NEIGHBOURS_OWNER_BYTES];
    bool stop_pending;   /* the starter's owner was released before the sweep began */
    bool stop;
    char owner[CAP_NEIGHBOURS_OWNER_BYTES];
    uint32_t own_address;
    uint32_t own_mask;
    uint32_t network;
    uint8_t prefix;
    bool check_ports;
    uint32_t total, asked, answered, kept, dropped, ports_unchecked;
    uint32_t started_ms, ended_ms;
    uint32_t started_count;   /* sweeps begun since boot: the budget */
    cap_neighbours_entry_t *table;
} sweep_t;

static sweep_t s_sweep;

/* The last refusal logged: the same one again within a few seconds is counted, not written, so a retrying script cannot
 * push the sweep's own begin and end lines out of the log. */
#define REFUSAL_QUIET_MS 5000u
static struct {
    bool logged;
    int32_t code;
    uint32_t at_ms, repeats;
} s_refused;

static const cap_neighbours_backend_t *backend(void) { return cap_neighbours_platform(); }

static void lock(void) { backend()->lock(); }
static void unlock(void) { backend()->unlock(); }

const char *cap_neighbours_state_name(cap_neighbours_state_t state)
{
    switch (state) {
    case CAP_NEIGHBOURS_STATE_IDLE: return "idle";
    case CAP_NEIGHBOURS_STATE_RUNNING: return "running";
    case CAP_NEIGHBOURS_STATE_ENDED: return "ended";
    }
    return "idle";
}

const char *cap_neighbours_end_name(cap_neighbours_end_t end)
{
    switch (end) {
    case CAP_NEIGHBOURS_END_NONE: return "";
    case CAP_NEIGHBOURS_END_DONE: return "done";
    case CAP_NEIGHBOURS_END_DEADLINE: return "deadline";
    case CAP_NEIGHBOURS_END_STOPPED: return "stopped";
    case CAP_NEIGHBOURS_END_LINK_LOST: return "link-lost";
    }
    return "";
}

const char *cap_neighbours_error_name(int32_t code)
{
    switch (code) {
    case CAP_NEIGHBOURS_ERR_ARGUMENT: return "argument";
    case CAP_NEIGHBOURS_ERR_NOT_GRANTED: return "not-granted";
    case CAP_NEIGHBOURS_ERR_BUSY: return "busy";
    case CAP_NEIGHBOURS_ERR_COOLDOWN: return "cooldown";
    case CAP_NEIGHBOURS_ERR_BUDGET: return "budget";
    case CAP_NEIGHBOURS_ERR_NO_ADDRESS: return "no-address";
    case CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE: return "subnet-too-wide";
    case CAP_NEIGHBOURS_ERR_NOT_ARP: return "not-arp";
    case CAP_NEIGHBOURS_ERR_NO_MEMORY: return "no-memory";
    case CAP_NEIGHBOURS_ERR_DENIED: return "denied";
    case CAP_NEIGHBOURS_ERR_SWEEP: return "sweep";
    default: return code >= 0 ? "ok" : "unknown";
    }
}

uint16_t cap_neighbours_port(size_t index) { return index < CAP_NEIGHBOURS_PORTS_COUNT ? PORTS[index] : 0; }

/* ------------------------------------------------------------------------------------------ the gates -- */

static bool owner_valid(const char *owner)
{
    return owner && owner[0] && strlen(owner) < CAP_NEIGHBOURS_OWNER_BYTES;
}

/* The prefix length of a contiguous mask, or -1: a mask with a hole in it is no subnet. */
static int prefix_of(uint32_t mask)
{
    uint32_t inverse = ~mask;
    return inverse & (inverse + 1) ? -1 : __builtin_popcount(mask);
}

/* The audit line of a refusal: its name and who asked, nothing else. */
int32_t cap_neighbours_refuse(int32_t code, const char *owner)
{
    uint32_t now = backend()->now_ms();
    lock();
    bool quiet = s_refused.logged && s_refused.code == code && now - s_refused.at_ms < REFUSAL_QUIET_MS;
    int32_t before = s_refused.code;
    uint32_t repeats = s_refused.repeats;
    if (quiet) {
        s_refused.repeats++;
    } else {
        s_refused.logged = true;
        s_refused.code = code;
        s_refused.at_ms = now;
        s_refused.repeats = 0;
    }
    unlock();
    if (!quiet && repeats) ESP_LOGW(TAG, "sweep refused %s %u more times", cap_neighbours_error_name(before), (unsigned) repeats);
    if (!quiet) ESP_LOGW(TAG, "sweep refused %s for %s", cap_neighbours_error_name(code), owner_valid(owner) ? owner : "?");
    return code;
}

/* Why a sweep may not begin now, from the budget and the clock; 0 when it may. Under the lock. */
static int32_t timing_refusal(uint32_t now)
{
    if (s_sweep.starting || s_sweep.state == CAP_NEIGHBOURS_STATE_RUNNING) return CAP_NEIGHBOURS_ERR_BUSY;
    if (s_sweep.started_count >= CAP_NEIGHBOURS_SWEEPS_MAX) return CAP_NEIGHBOURS_ERR_BUDGET;
    if (s_sweep.state == CAP_NEIGHBOURS_STATE_ENDED && now - s_sweep.ended_ms < CAP_NEIGHBOURS_COOLDOWN_MS)
        return CAP_NEIGHBOURS_ERR_COOLDOWN;
    return 0;
}

/* Why this interface may not be swept; 0, with its prefix, when it may. */
static int32_t subnet_refusal(const neighbours_own_t *own, int *prefix)
{
    *prefix = prefix_of(own->mask);
    if (!own->address || *prefix < 0) return CAP_NEIGHBOURS_ERR_NO_ADDRESS;
    if (*prefix < PREFIX_WIDEST) return CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE;
    if (!own->arp) return CAP_NEIGHBOURS_ERR_NOT_ARP;
    return 0;
}

/* ------------------------------------------------------------------------------------------ the sweep -- */

static uint32_t first_address(uint32_t network) { return network + 1; }
static uint32_t last_address(uint32_t network, int prefix) { return network + ((1u << (32 - prefix)) - 1) - 1; }   /* prefix 24..32 */

/* Addresses a sweep asks: the subnet's hosts less the panel's own. A /31 and a /32 have none to ask. */
static uint32_t asked_total(uint32_t network, int prefix, uint32_t own_address)
{
    if (prefix >= 31) return 0;
    uint32_t hosts = last_address(network, prefix) - first_address(network) + 1;
    bool own_inside = own_address >= first_address(network) && own_address <= last_address(network, prefix);
    return own_inside ? hosts - 1 : hosts;
}

/* The subnet being swept as "192.168.1.0/24"; constant for the sweep's life. */
static void print_subnet(char *out, size_t room)
{
    snprintf(out, room, "%u.%u.%u.%u/%u", (unsigned) (s_sweep.network >> 24), (unsigned) (s_sweep.network >> 16 & 255),
             (unsigned) (s_sweep.network >> 8 & 255), (unsigned) (s_sweep.network & 255), (unsigned) s_sweep.prefix);
}

static void sweep_body(void *unused);

int32_t cap_neighbours_sweep_start(bool check_ports, const char *owner)
{
    if (!owner_valid(owner)) return cap_neighbours_refuse(CAP_NEIGHBOURS_ERR_ARGUMENT, owner);
    const cap_neighbours_backend_t *platform = backend();
    lock();
    int32_t refusal = timing_refusal(platform->now_ms());
    if (!refusal) {
        s_sweep.starting = true;
        s_sweep.stop_pending = false;
        snprintf(s_sweep.starting_owner, sizeof s_sweep.starting_owner, "%s", owner);
    }
    unlock();
    if (refusal) return cap_neighbours_refuse(refusal, owner);

    neighbours_own_t own = {0};
    int prefix = 0;
    refusal = platform->own(&own) != 0 ? CAP_NEIGHBOURS_ERR_NO_ADDRESS : subnet_refusal(&own, &prefix);
    cap_neighbours_entry_t *table = s_sweep.table;
    if (!refusal && !table) {
        table = platform->allocate(CAP_NEIGHBOURS_HOSTS_MAX * sizeof *table);
        if (!table) refusal = CAP_NEIGHBOURS_ERR_NO_MEMORY;
    }
    lock();
    sweep_t before = s_sweep;
    before.starting = false;
    s_sweep.starting = false;
    int32_t sweep = 0;
    char subnet[24] = "";
    if (!refusal) {
        sweep = ++s_sweep.last_id;
        s_sweep.sweep = sweep;
        s_sweep.table = table;
        s_sweep.state = CAP_NEIGHBOURS_STATE_RUNNING;
        s_sweep.end = CAP_NEIGHBOURS_END_NONE;
        s_sweep.stop = s_sweep.stop_pending;
        snprintf(s_sweep.owner, sizeof s_sweep.owner, "%s", owner);
        s_sweep.own_address = own.address;
        s_sweep.own_mask = own.mask;
        s_sweep.network = own.address & own.mask;
        s_sweep.prefix = (uint8_t) prefix;
        s_sweep.check_ports = check_ports;
        s_sweep.total = asked_total(s_sweep.network, prefix, own.address);
        s_sweep.asked = s_sweep.answered = s_sweep.kept = s_sweep.dropped = s_sweep.ports_unchecked = 0;
        s_sweep.started_ms = platform->now_ms();
        s_sweep.started_count++;
        print_subnet(subnet, sizeof subnet);
    }
    uint32_t total = s_sweep.total;
    unlock();
    if (refusal) return cap_neighbours_refuse(refusal, owner);

    ESP_LOGW(TAG, "sweep %d begins <Redact>%s</Redact> for %s: %u addresses, ports %s", (int) sweep, subnet, owner, (unsigned) total,
             check_ports ? "yes" : "no");
    net_console_log("scanning %s 0/%u", subnet, (unsigned) total);
    if (platform->launch(sweep_body, NULL) != 0) {
        lock();
        s_sweep = before;
        s_sweep.table = table;
        unlock();
        return cap_neighbours_refuse(CAP_NEIGHBOURS_ERR_NO_MEMORY, owner);
    }
    return sweep;
}

/* Why the sweep must end now (STOPPED, DEADLINE), or NONE. */
static cap_neighbours_end_t must_end(void)
{
    uint32_t now = backend()->now_ms();
    lock();
    bool stop = s_sweep.stop;
    uint32_t started = s_sweep.started_ms;
    unlock();
    if (stop) return CAP_NEIGHBOURS_END_STOPPED;
    return now - started >= CAP_NEIGHBOURS_DEADLINE_MS ? CAP_NEIGHBOURS_END_DEADLINE : CAP_NEIGHBOURS_END_NONE;
}

/* Sleeps `milliseconds` in slices, looking at stop and the deadline after each; the reason to end, or NONE. */
static cap_neighbours_end_t pause_for(uint32_t milliseconds)
{
    while (milliseconds) {
        uint32_t slice = milliseconds < SLICE_MS ? milliseconds : SLICE_MS;
        backend()->sleep_ms(slice);
        milliseconds -= slice;
        cap_neighbours_end_t reason = must_end();
        if (reason) return reason;
    }
    return CAP_NEIGHBOURS_END_NONE;
}

/* The interface still holds the address and mask the sweep began with. */
static bool still_ours(void)
{
    neighbours_own_t own = {0};
    lock();
    uint32_t address = s_sweep.own_address, mask = s_sweep.own_mask;
    unlock();
    return backend()->own(&own) == 0 && own.address == address && own.mask == mask;
}

static void count_progress(uint32_t asked)
{
    lock();
    s_sweep.asked = asked;
    uint32_t total = s_sweep.total;
    unlock();
    if (asked % PROGRESS_STEP == 0 && asked < total) {
        char subnet[24];
        print_subnet(subnet, sizeof subnet);
        net_console_log("scanning %s %u/%u", subnet, (unsigned) asked, (unsigned) total);
    }
}

/* Reads what the batch's addresses answered: kept up to the table's size, the rest counted. False when the stack
 * would not say. */
static bool read_answers(const uint32_t *addresses, size_t count)
{
    for (size_t index = 0; index < count; index++) {
        cap_neighbours_entry_t entry = {.ipv4 = addresses[index]};
        int32_t answer = backend()->arp_answer(addresses[index], entry.mac);
        if (answer < 0) return false;
        if (!answer) continue;
        entry.mac_locally_administered = (entry.mac[0] & 0x02) != 0;
        lock();
        s_sweep.answered++;
        if (s_sweep.kept < CAP_NEIGHBOURS_HOSTS_MAX) s_sweep.table[s_sweep.kept++] = entry;
        else s_sweep.dropped++;
        unlock();
    }
    return true;
}

/* One ARP request per address of the subnet, in batches, each batch read before the next begins. */
static cap_neighbours_end_t ask_subnet(void)
{
    uint32_t network = s_sweep.network, own_address = s_sweep.own_address;
    int prefix = s_sweep.prefix;
    if (prefix >= 31) return CAP_NEIGHBOURS_END_NONE;   /* no host to ask, and last_address() is not an address */
    uint32_t batch[ARP_BATCH];
    size_t held = 0;
    uint32_t asked = 0;
    for (uint32_t address = first_address(network); address <= last_address(network, prefix); address++) {
        if (address == own_address) continue;
        cap_neighbours_end_t reason = must_end();
        if (reason) return reason;
        if (!still_ours()) return CAP_NEIGHBOURS_END_LINK_LOST;
        if (backend()->arp_ask(address) != 0) return CAP_NEIGHBOURS_END_LINK_LOST;
        batch[held++] = address;
        count_progress(++asked);
        if ((reason = pause_for(ARP_GAP_MS))) return reason;
        if (held == ARP_BATCH) {
            if ((reason = pause_for(ARP_WAIT_MS))) return reason;
            if (!read_answers(batch, held)) return CAP_NEIGHBOURS_END_LINK_LOST;
            held = 0;
        }
    }
    if (held) {
        cap_neighbours_end_t reason = pause_for(ARP_WAIT_MS);
        if (reason) return reason;
        if (!read_answers(batch, held)) return CAP_NEIGHBOURS_END_LINK_LOST;
    }
    return CAP_NEIGHBOURS_END_NONE;
}

/* Connects to each fixed port of each kept host, one at a time, and closes. Only the table's hosts are reached. */
static cap_neighbours_end_t probe_ports(void)
{
    lock();
    uint32_t kept = s_sweep.kept;
    unlock();
    if (kept) net_console_log("checking ports on %u hosts", (unsigned) kept);
    for (uint32_t step = 0; step < kept * CAP_NEIGHBOURS_PORTS_COUNT; step++) {
        uint32_t host = step / CAP_NEIGHBOURS_PORTS_COUNT;
        size_t port_index = step % CAP_NEIGHBOURS_PORTS_COUNT;
        cap_neighbours_end_t reason = step ? pause_for(PROBE_GAP_MS) : must_end();
        if (reason) return reason;
        if (!still_ours()) return CAP_NEIGHBOURS_END_LINK_LOST;
        bool open = backend()->port_open(s_sweep.table[host].ipv4, PORTS[port_index], PROBE_MS);
        lock();
        if (open) s_sweep.table[host].open_ports |= (uint8_t) (1u << port_index);
        if (port_index + 1 == CAP_NEIGHBOURS_PORTS_COUNT) {
            s_sweep.table[host].ports_checked = true;
            s_sweep.ports_unchecked--;
        }
        unlock();
    }
    return CAP_NEIGHBOURS_END_NONE;
}

static void sweep_body(void *unused)
{
    (void) unused;
    cap_neighbours_end_t reason = ask_subnet();
    lock();
    if (s_sweep.check_ports) s_sweep.ports_unchecked = s_sweep.kept;   /* every host, until its ports are tried */
    unlock();
    if (!reason && s_sweep.check_ports) reason = probe_ports();
    lock();
    s_sweep.state = CAP_NEIGHBOURS_STATE_ENDED;
    s_sweep.end = reason ? reason : CAP_NEIGHBOURS_END_DONE;
    s_sweep.ended_ms = backend()->now_ms();
    sweep_t done = s_sweep;
    unlock();
    char subnet[24];
    print_subnet(subnet, sizeof subnet);
    ESP_LOGW(TAG, "sweep %d ended %s <Redact>%s</Redact>: asked %u of %u, answered %u, kept %u, dropped %u, ports unchecked %u, %u ms",
             (int) done.sweep, cap_neighbours_end_name(done.end), subnet, (unsigned) done.asked, (unsigned) done.total,
             (unsigned) done.answered, (unsigned) done.kept, (unsigned) done.dropped, (unsigned) done.ports_unchecked,
             (unsigned) (done.ended_ms - done.started_ms));
    if (done.end == CAP_NEIGHBOURS_END_DONE)
        net_console_log("scan done %s: %u found%s", subnet, (unsigned) done.kept, done.dropped ? ", more not listed" : "");
    else
        net_console_log("scan ended (%s): %u found, %u not asked", cap_neighbours_end_name(done.end),
                        (unsigned) done.kept, (unsigned) (done.total - done.asked));
}

/* -------------------------------------------------------------------------------------- the callers' side -- */

/* Whether `sweep` is the latest and `owner` runs it: 0, or SWEEP, DENIED. Under the lock. */
static int32_t owned_by(int32_t sweep, const char *owner)
{
    if (sweep <= 0 || sweep != s_sweep.sweep) return CAP_NEIGHBOURS_ERR_SWEEP;
    return strcmp(owner, s_sweep.owner) ? CAP_NEIGHBOURS_ERR_DENIED : 0;
}

int32_t cap_neighbours_stop(int32_t sweep, const char *owner)
{
    if (!owner_valid(owner)) return CAP_NEIGHBOURS_ERR_ARGUMENT;
    lock();
    int32_t answer = owned_by(sweep, owner);
    if (!answer && s_sweep.state == CAP_NEIGHBOURS_STATE_RUNNING) s_sweep.stop = true;
    unlock();
    return answer;
}

int32_t cap_neighbours_status(cap_neighbours_status_t *out)
{
    if (!out) return CAP_NEIGHBOURS_ERR_ARGUMENT;
    uint32_t now = backend()->now_ms();
    lock();
    *out = (cap_neighbours_status_t) {
        .sweep = s_sweep.sweep,
        .state = s_sweep.state,
        .end = s_sweep.end,
        .network = s_sweep.network,
        .prefix = s_sweep.prefix,
        .check_ports = s_sweep.check_ports,
        .total = s_sweep.total,
        .asked = s_sweep.asked,
        .answered = s_sweep.answered,
        .kept = s_sweep.kept,
        .dropped = s_sweep.dropped,
        .ports_unchecked = s_sweep.ports_unchecked,
        .sweeps_left = CAP_NEIGHBOURS_SWEEPS_MAX - s_sweep.started_count,
    };
    if (s_sweep.state == CAP_NEIGHBOURS_STATE_RUNNING) {
        out->elapsed_ms = now - s_sweep.started_ms;
    } else if (s_sweep.state == CAP_NEIGHBOURS_STATE_ENDED) {
        uint32_t since_end = now - s_sweep.ended_ms;
        out->elapsed_ms = s_sweep.ended_ms - s_sweep.started_ms;
        out->cooldown_ms = since_end < CAP_NEIGHBOURS_COOLDOWN_MS ? CAP_NEIGHBOURS_COOLDOWN_MS - since_end : 0;
    }
    unlock();
    return 0;
}

int32_t cap_neighbours_read(int32_t sweep, uint32_t cursor, cap_neighbours_entry_t *out, const char *owner)
{
    if (!out || !owner_valid(owner)) return CAP_NEIGHBOURS_ERR_ARGUMENT;
    lock();
    int32_t answer = owned_by(sweep, owner);
    if (!answer && cursor > s_sweep.kept) answer = CAP_NEIGHBOURS_ERR_ARGUMENT;
    if (!answer && cursor < s_sweep.kept) {
        *out = s_sweep.table[cursor];
        answer = 1;
    }
    unlock();
    return answer;
}

size_t cap_neighbours_release_owner(const char *owner)
{
    if (!owner_valid(owner)) return 0;
    size_t stopped = 0;
    lock();
    if (s_sweep.state == CAP_NEIGHBOURS_STATE_RUNNING && !strcmp(owner, s_sweep.owner)) {
        s_sweep.stop = true;
        stopped = 1;
    } else if (s_sweep.starting && !strcmp(owner, s_sweep.starting_owner)) {
        s_sweep.stop_pending = true;   /* the start in flight begins its sweep already stopped */
        stopped = 1;
    }
    unlock();
    return stopped;
}
