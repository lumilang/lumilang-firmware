/* @req NET-8
 *
 * The `neighbours` capability over a mock network.
 *
 * @double-uses-real plugin/caps/cap_neighbours/cap_neighbours.c
 *
 * Only neighbours_backend.h's leaf is here: an interface, live hosts with ports, a clock that moves by the sweep's own
 * sleeps and probes, and a record of every request and probe. A test runs the launched sweep on its own thread; a hook
 * sees the clock at each sleep. Not seen: lwIP's ten-entry table, late answers.
 */
#include <stdlib.h>
#include <string.h>

#include "cap_neighbours.h"
#include "fakes.h"
#include "../../caps/cap_neighbours/neighbours_backend.h"

enum { HOSTS_MAX = 80, ASKS_MAX = 300, PROBES_MAX = 600 };

typedef struct {
    uint32_t address;
    uint8_t mac[6];
    uint16_t open_ports[CAP_NEIGHBOURS_PORTS_COUNT];
    size_t open_count;
    bool answers_arp;
} fake_host_t;

static uint32_t s_now;
static neighbours_own_t s_own;
static bool s_has_own;
static fake_host_t s_hosts[HOSTS_MAX];
static size_t s_host_count;
static uint32_t s_asks[ASKS_MAX], s_ask_times[ASKS_MAX];
static size_t s_ask_count;
static struct {
    uint32_t address, timeout_ms;
    uint16_t port;
} s_probes[PROBES_MAX];
static size_t s_probe_count;
static bool s_filtered, s_allocation_fails, s_launch_fails, s_ask_fails, s_answer_fails, s_runs_at_launch;
static void (*s_body)(void *);
static void *s_argument;
static int s_launches, s_lock_depth;
static void (*s_hook)(uint32_t now_ms);
static void (*s_own_hook)(void);

void fake_neighbours_reset(void)
{
    s_now = 1000;
    s_own = (neighbours_own_t) {0};
    s_has_own = false;
    memset(s_hosts, 0, sizeof s_hosts);
    s_host_count = s_ask_count = s_probe_count = 0;
    s_filtered = s_allocation_fails = s_launch_fails = s_ask_fails = s_answer_fails = s_runs_at_launch = false;
    s_body = NULL;
    s_argument = NULL;
    s_launches = s_lock_depth = 0;
    s_hook = NULL;
    s_own_hook = NULL;
}

void fake_neighbours_interface(uint32_t address, uint32_t mask, bool arp)
{
    s_own = (neighbours_own_t) {.address = address, .mask = mask, .arp = arp};
    s_has_own = true;
}

void fake_neighbours_no_interface(void) { s_has_own = false; }

void fake_neighbours_host(uint32_t address, const uint8_t mac[6])
{
    if (s_host_count == HOSTS_MAX) return;
    fake_host_t *host = &s_hosts[s_host_count++];
    host->address = address;
    host->answers_arp = true;
    memcpy(host->mac, mac, 6);
}

void fake_neighbours_silent_host(uint32_t address)
{
    if (s_host_count == HOSTS_MAX) return;
    s_hosts[s_host_count].address = address;
    s_hosts[s_host_count++].answers_arp = false;
}

void fake_neighbours_open_port(uint32_t address, uint16_t port)
{
    for (size_t index = 0; index < s_host_count; index++)
        if (s_hosts[index].address == address && s_hosts[index].open_count < CAP_NEIGHBOURS_PORTS_COUNT)
            s_hosts[index].open_ports[s_hosts[index].open_count++] = port;
}

void fake_neighbours_filtered(bool filtered) { s_filtered = filtered; }
void fake_neighbours_allocation_fails(bool fails) { s_allocation_fails = fails; }
void fake_neighbours_launch_fails(bool fails) { s_launch_fails = fails; }
void fake_neighbours_ask_fails(bool fails) { s_ask_fails = fails; }
void fake_neighbours_runs_at_launch(bool runs) { s_runs_at_launch = runs; }
void fake_neighbours_answer_fails(bool fails) { s_answer_fails = fails; }
void fake_neighbours_on_own(void (*hook)(void)) { s_own_hook = hook; }
void fake_neighbours_advance(uint32_t milliseconds) { s_now += milliseconds; }
uint32_t fake_neighbours_now(void) { return s_now; }
void fake_neighbours_on_sleep(void (*hook)(uint32_t now_ms)) { s_hook = hook; }

bool fake_neighbours_run(void)
{
    void (*body)(void *) = s_body;
    s_body = NULL;
    if (!body) return false;
    body(s_argument);
    return true;
}

size_t fake_neighbours_asks(void) { return s_ask_count; }
uint32_t fake_neighbours_ask_address(size_t index) { return index < s_ask_count ? s_asks[index] : 0; }
uint32_t fake_neighbours_ask_time(size_t index) { return index < s_ask_count ? s_ask_times[index] : 0; }
size_t fake_neighbours_probes(void) { return s_probe_count; }
uint32_t fake_neighbours_probe_address(size_t index) { return index < s_probe_count ? s_probes[index].address : 0; }
uint16_t fake_neighbours_probe_port(size_t index) { return index < s_probe_count ? s_probes[index].port : 0; }
uint32_t fake_neighbours_probe_timeout(size_t index) { return index < s_probe_count ? s_probes[index].timeout_ms : 0; }
int fake_neighbours_launches(void) { return s_launches; }
int fake_neighbours_lock_depth(void) { return s_lock_depth; }

/* --------------------------------------------------------------------------------------- the backend -- */

static int32_t fake_own(neighbours_own_t *out)
{
    if (s_own_hook) s_own_hook();
    if (!s_has_own || !s_own.address) return -1;
    *out = s_own;
    return 0;
}

static int32_t fake_arp_ask(uint32_t address)
{
    if (s_ask_fails || !s_has_own) return -1;
    if (s_ask_count < ASKS_MAX) {
        s_asks[s_ask_count] = address;
        s_ask_times[s_ask_count++] = s_now;
    }
    return 0;
}

/* A host answers only an address that was asked: the real table holds an entry for no other. */
static int32_t fake_arp_answer(uint32_t address, uint8_t mac[6])
{
    if (s_answer_fails) return -1;
    bool asked = false;
    for (size_t index = 0; index < s_ask_count; index++) asked = asked || s_asks[index] == address;
    for (size_t index = 0; asked && index < s_host_count; index++) {
        if (s_hosts[index].address != address || !s_hosts[index].answers_arp) continue;
        memcpy(mac, s_hosts[index].mac, 6);
        return 1;
    }
    return 0;
}

static bool fake_port_open(uint32_t address, uint16_t port, uint32_t timeout_ms)
{
    if (s_probe_count < PROBES_MAX) {
        s_probes[s_probe_count].address = address;
        s_probes[s_probe_count].port = port;
        s_probes[s_probe_count++].timeout_ms = timeout_ms;
    }
    for (size_t index = 0; index < s_host_count; index++) {
        if (s_hosts[index].address != address) continue;
        for (size_t slot = 0; slot < s_hosts[index].open_count; slot++) {
            if (s_hosts[index].open_ports[slot] == port) {
                s_now += 2;
                return true;
            }
        }
    }
    s_now += s_filtered ? timeout_ms : 1;   /* a filtered port costs the whole timeout, a refusal a millisecond */
    return false;
}

static uint32_t fake_now(void) { return s_now; }

static void fake_sleep(uint32_t milliseconds)
{
    s_now += milliseconds;
    if (s_hook) s_hook(s_now);
}

static void *fake_allocate(size_t bytes) { return s_allocation_fails ? NULL : calloc(1, bytes); }
static void fake_lock(void) { s_lock_depth++; }
static void fake_unlock(void) { s_lock_depth--; }

static int32_t fake_launch(void (*body)(void *), void *argument)
{
    if (s_launch_fails) return -1;
    s_body = body;
    s_argument = argument;
    s_launches++;
    if (s_runs_at_launch) fake_neighbours_run();
    return 0;
}

static const cap_neighbours_backend_t FAKE_BACKEND = {
    .own = fake_own,
    .arp_ask = fake_arp_ask,
    .arp_answer = fake_arp_answer,
    .port_open = fake_port_open,
    .now_ms = fake_now,
    .sleep_ms = fake_sleep,
    .allocate = fake_allocate,
    .lock = fake_lock,
    .unlock = fake_unlock,
    .launch = fake_launch,
};

const cap_neighbours_backend_t *cap_neighbours_platform(void) { return &FAKE_BACKEND; }
