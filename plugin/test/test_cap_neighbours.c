/* @req NET-8
 *
 * cap_neighbours.c, unchanged, over the mock network of fake_cap_neighbours.c. Each case runs in a process of its own,
 * since the core's state is the image's: one sweep, six a boot.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_neighbours test_cap_neighbours.c ../caps/cap_neighbours/cap_neighbours.c \
 *        ../host/fakes/fake_cap_neighbours.c ../host/core/host_console.c -I../caps/cap_neighbours/include \
 *        -I../host/fakes -I../host/shim
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cap_neighbours.h"
#include "esp_log.h"
#include "fakes.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;
void esp_log_level_set(const char *tag, esp_log_level_t level) { (void) tag; host_log_level = level; }

#define ADDRESS(a, b, c, d) (((uint32_t) (a) << 24) | ((uint32_t) (b) << 16) | ((uint32_t) (c) << 8) | (uint32_t) (d))
#define MASK24 ADDRESS(255, 255, 255, 0)
#define OWN ADDRESS(192, 168, 1, 20)
#define NETWORK ADDRESS(192, 168, 1, 0)
#define OWNER "script"

/* The signature is the gate: no target and no port can be passed. A parameter added to any of these stops the build. */
_Static_assert(_Generic(&cap_neighbours_sweep_start, int32_t (*)(bool, const char *): 1, default: 0),
               "a sweep takes whether to check ports, and its owner: no target, no port");
_Static_assert(_Generic(&cap_neighbours_stop, int32_t (*)(int32_t, const char *): 1, default: 0), "stop");
_Static_assert(_Generic(&cap_neighbours_status, int32_t (*)(cap_neighbours_status_t *): 1, default: 0), "status");
_Static_assert(_Generic(&cap_neighbours_read, int32_t (*)(int32_t, uint32_t, cap_neighbours_entry_t *, const char *): 1,
                        default: 0), "read");

static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static const uint8_t MAC_VENDOR[6] = {0x3c, 0x84, 0x6a, 0x11, 0x22, 0x33};
static const uint8_t MAC_RANDOM[6] = {0x02, 0xca, 0xfe, 0xba, 0xbe, 0x44};   /* bit 1 set: locally administered */

static cap_neighbours_status_t status(void)
{
    cap_neighbours_status_t out;
    cap_neighbours_status(&out);
    return out;
}

static void interface(uint32_t address, uint32_t mask)
{
    fake_neighbours_interface(address, mask, true);
}

static int32_t start(bool check_ports) { return cap_neighbours_sweep_start(check_ports, OWNER); }

/* A sweep started and run to its end. */
static int32_t sweep(bool check_ports)
{
    int32_t id = start(check_ports);
    ok(id > 0, "the sweep starts");
    ok(fake_neighbours_run(), "it was launched");
    return id;
}

/* ---------------------------------------------------------------------------------------- the subnet -- */

/* Every address asked lies in the subnet, is not its network or broadcast address or the panel's own, and is asked once. */
static void asks_inside(uint32_t own, uint32_t mask, uint32_t expected, const char *what)
{
    interface(own, mask);
    sweep(false);
    uint32_t network = own & mask, broadcast = network | ~mask;
    int inside = 1, once = 1;
    for (size_t index = 0; index < fake_neighbours_asks(); index++) {
        uint32_t address = fake_neighbours_ask_address(index);
        if ((address & mask) != network || address == network || address == broadcast || address == own) inside = 0;
        for (size_t earlier = 0; earlier < index; earlier++)
            if (fake_neighbours_ask_address(earlier) == address) once = 0;
    }
    char line[96];
    snprintf(line, sizeof line, "%s: only addresses of the subnet, not its ends nor the panel, are asked", what);
    ok(inside, line);
    snprintf(line, sizeof line, "%s: each address is asked once, no retry", what);
    ok(once, line);
    snprintf(line, sizeof line, "%s: %u addresses asked", what, (unsigned) expected);
    ok(fake_neighbours_asks() == expected && status().asked == expected && status().total == expected, line);
    ok(status().end == CAP_NEIGHBOURS_END_DONE && status().prefix >= 24, "it ends done");
}

static void subnet_24(void)
{
    asks_inside(OWN, MASK24, 253, "/24");
    cap_neighbours_status_t now = status();
    ok(now.network == NETWORK && now.prefix == 24, "the status names the subnet 192.168.1.0/24");
}

static void subnet_narrower(void)
{
    asks_inside(ADDRESS(192, 168, 1, 40), ADDRESS(255, 255, 255, 224), 29, "/27");
}

static void subnet_unaligned(void)
{
    asks_inside(ADDRESS(10, 1, 2, 130), ADDRESS(255, 255, 255, 128), 125, "/25 at 10.1.2.128");
}

static void subnet_30(void) { asks_inside(ADDRESS(10, 0, 0, 5), ADDRESS(255, 255, 255, 252), 1, "/30"); }

/* A /31 and a /32 have no neighbour to ask: the sweep ends done with nothing sent. */
static void subnet_tiny(void)
{
    interface(ADDRESS(10, 0, 0, 5), ADDRESS(255, 255, 255, 254));
    sweep(true);
    ok(fake_neighbours_asks() == 0 && fake_neighbours_probes() == 0 && status().end == CAP_NEIGHBOURS_END_DONE,
       "a /31 sweeps nothing");
    ok(status().sweeps_left == CAP_NEIGHBOURS_SWEEPS_MAX - 1, "and counts as a sweep");
}

static void subnet_single(void)
{
    interface(ADDRESS(10, 0, 0, 5), ADDRESS(255, 255, 255, 255));
    sweep(false);
    ok(fake_neighbours_asks() == 0 && status().end == CAP_NEIGHBOURS_END_DONE && status().total == 0,
       "a /32 sweeps nothing");
}

/* A host that cannot run the sweep's own context lets the fake run it inside the start. */
static void runs_at_launch(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_runs_at_launch(true);
    ok(start(false) == 1 && status().state == CAP_NEIGHBOURS_STATE_ENDED && status().kept == 1 && fake_neighbours_launches() == 1,
       "the sweep ran to its end inside its start");
}

/* ----------------------------------------------------------------------------------------- refusals -- */

static int32_t refused(bool check_ports, const char *owner) { return cap_neighbours_sweep_start(check_ports, owner); }

static void refusals(void)
{
    char long_owner[CAP_NEIGHBOURS_OWNER_BYTES + 1];
    memset(long_owner, 'x', CAP_NEIGHBOURS_OWNER_BYTES);
    long_owner[CAP_NEIGHBOURS_OWNER_BYTES] = '\0';
    interface(OWN, MASK24);
    ok(refused(false, NULL) == CAP_NEIGHBOURS_ERR_ARGUMENT && refused(false, "") == CAP_NEIGHBOURS_ERR_ARGUMENT &&
           refused(false, long_owner) == CAP_NEIGHBOURS_ERR_ARGUMENT,
       "no owner, an empty one and a long one are refused");

    fake_neighbours_no_interface();
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NO_ADDRESS, "no interface is no-address");
    fake_neighbours_interface(0, MASK24, true);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NO_ADDRESS, "address 0 is no-address");
    interface(OWN, ADDRESS(255, 255, 0, 255));
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NO_ADDRESS, "a mask with a hole is no-address, not a wide subnet");

    interface(OWN, ADDRESS(255, 255, 254, 0));
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE, "a /23 is subnet-too-wide");
    interface(OWN, ADDRESS(255, 255, 0, 0));
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE, "a /16 is subnet-too-wide");
    interface(ADDRESS(10, 1, 2, 3), ADDRESS(255, 0, 0, 0));
    ok(refused(true, OWNER) == CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE, "a /8 is subnet-too-wide");
    interface(OWN, 0);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE, "a mask of 0 is subnet-too-wide");

    fake_neighbours_interface(OWN, MASK24, false);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NOT_ARP, "an interface with no ARP is not-arp");

    interface(OWN, MASK24);
    fake_neighbours_allocation_fails(true);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NO_MEMORY, "no room for the table is no-memory");
    fake_neighbours_allocation_fails(false);
    fake_neighbours_launch_fails(true);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_NO_MEMORY, "a sweep that cannot be launched is no-memory");
    fake_neighbours_launch_fails(false);

    ok(fake_neighbours_asks() == 0 && fake_neighbours_probes() == 0, "no refusal sent a packet");
    ok(status().sweeps_left == CAP_NEIGHBOURS_SWEEPS_MAX && status().sweep == 0 && status().state == CAP_NEIGHBOURS_STATE_IDLE,
       "no refusal counted, none left a sweep behind");
    ok(start(false) > 0, "and the first sweep after them starts");
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_BUSY, "a second one while it runs is busy");
    ok(status().sweeps_left == CAP_NEIGHBOURS_SWEEPS_MAX - 1, "busy did not count");
    ok(fake_neighbours_lock_depth() == 0, "every lock was released");
}

static void error_names(void)
{
    ok(!strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_SUBNET_TOO_WIDE), "subnet-too-wide") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_NO_ADDRESS), "no-address") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_NOT_ARP), "not-arp") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_BUSY), "busy") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_COOLDOWN), "cooldown") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_BUDGET), "budget") &&
           !strcmp(cap_neighbours_error_name(CAP_NEIGHBOURS_ERR_NOT_GRANTED), "not-granted") &&
           !strcmp(cap_neighbours_error_name(0), "ok"),
       "every refusal has the name the issue gives it");
    ok(!strcmp(cap_neighbours_end_name(CAP_NEIGHBOURS_END_DONE), "done") &&
           !strcmp(cap_neighbours_end_name(CAP_NEIGHBOURS_END_DEADLINE), "deadline") &&
           !strcmp(cap_neighbours_end_name(CAP_NEIGHBOURS_END_STOPPED), "stopped") &&
           !strcmp(cap_neighbours_end_name(CAP_NEIGHBOURS_END_LINK_LOST), "link-lost"),
       "every end has its name");
}

/* ----------------------------------------------------------------------------------- the table, by cursor -- */

static void table_and_owner(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_host(ADDRESS(192, 168, 1, 77), MAC_RANDOM);
    fake_neighbours_host(ADDRESS(192, 168, 1, 99), MAC_VENDOR);
    int32_t id = sweep(false);
    cap_neighbours_status_t now = status();
    ok(now.answered == 3 && now.kept == 3 && now.dropped == 0, "three answered, three kept");
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(id, 0, &entry, OWNER) == 1 && entry.ipv4 == ADDRESS(192, 168, 1, 1) &&
           !memcmp(entry.mac, MAC_VENDOR, 6) && !entry.mac_locally_administered && !entry.ports_checked &&
           entry.open_ports == 0,
       "the first entry is the first host, with its MAC, not locally administered, no ports checked");
    ok(cap_neighbours_read(id, 1, &entry, OWNER) == 1 && entry.ipv4 == ADDRESS(192, 168, 1, 77) &&
           entry.mac_locally_administered,
       "the second is the next, and a locally administered MAC says so");
    ok(cap_neighbours_read(id, 2, &entry, OWNER) == 1 && entry.ipv4 == ADDRESS(192, 168, 1, 99), "the third");
    ok(cap_neighbours_read(id, 3, &entry, OWNER) == 0, "a cursor at the end reads nothing yet");
    ok(cap_neighbours_read(id, 4, &entry, OWNER) == CAP_NEIGHBOURS_ERR_ARGUMENT, "a cursor past the end is refused");
    ok(cap_neighbours_read(id, 0, &entry, "intruder") == CAP_NEIGHBOURS_ERR_DENIED, "another owner reads nothing");
    ok(cap_neighbours_read(id + 1, 0, &entry, OWNER) == CAP_NEIGHBOURS_ERR_SWEEP &&
           cap_neighbours_read(0, 0, &entry, OWNER) == CAP_NEIGHBOURS_ERR_SWEEP, "a sweep that is not the latest is refused");
    ok(cap_neighbours_read(id, 0, NULL, OWNER) == CAP_NEIGHBOURS_ERR_ARGUMENT &&
           cap_neighbours_read(id, 0, &entry, NULL) == CAP_NEIGHBOURS_ERR_ARGUMENT, "no room and no owner are refused");
    ok(cap_neighbours_stop(id, "intruder") == CAP_NEIGHBOURS_ERR_DENIED, "another owner cannot stop it either");
    ok(cap_neighbours_stop(id, OWNER) == 0, "stopping an ended sweep answers 0");
    ok(cap_neighbours_stop(id + 1, OWNER) == CAP_NEIGHBOURS_ERR_SWEEP, "stopping an unknown sweep is refused");
    ok(cap_neighbours_status(NULL) == CAP_NEIGHBOURS_ERR_ARGUMENT, "status wants room");
    ok(fake_neighbours_lock_depth() == 0, "every lock was released");
}

/* More than 64 answers: 64 kept in the order they answered, the rest counted, none lost silently. */
static void table_cap(void)
{
    interface(OWN, MASK24);
    for (unsigned host = 1; host <= 70; host++) fake_neighbours_host(ADDRESS(192, 168, 1, 100 + host), MAC_VENDOR);
    int32_t id = sweep(false);
    cap_neighbours_status_t now = status();
    ok(now.answered == 70 && now.kept == CAP_NEIGHBOURS_HOSTS_MAX && now.dropped == 6, "70 answered: 64 kept, 6 dropped");
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(id, 63, &entry, OWNER) == 1 && entry.ipv4 == ADDRESS(192, 168, 1, 164), "the 64th kept is the 64th to answer");
    ok(cap_neighbours_read(id, 64, &entry, OWNER) == 0, "there is no 65th");
}

/* A new sweep replaces the table; the old one stays readable until then. */
static void table_replaced(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    int32_t first = sweep(false);
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(first, 0, &entry, OWNER) == 1, "an ended sweep stays readable");
    fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS);
    int32_t second = sweep(false);
    ok(second == first + 1, "the next sweep has the next id");
    ok(cap_neighbours_read(first, 0, &entry, OWNER) == CAP_NEIGHBOURS_ERR_SWEEP, "the old one is gone");
    ok(cap_neighbours_read(second, 0, &entry, OWNER) == 1, "the new one reads");
}

/* ---------------------------------------------------------------------------------------------- ports -- */

static void ports(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_host(ADDRESS(192, 168, 1, 77), MAC_RANDOM);
    fake_neighbours_silent_host(ADDRESS(192, 168, 1, 50));   /* takes TCP on port 80 but never answered ARP */
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 1), 80);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 1), 22);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 77), 1883);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 50), 80);
    int32_t id = sweep(true);
    const uint16_t list[CAP_NEIGHBOURS_PORTS_COUNT] = {80, 443, 631, 1883, 8080, 8123, 9100, 22};
    int exact = 1;
    for (size_t index = 0; index < CAP_NEIGHBOURS_PORTS_COUNT; index++) exact = exact && cap_neighbours_port(index) == list[index];
    ok(exact && cap_neighbours_port(CAP_NEIGHBOURS_PORTS_COUNT) == 0, "the fixed list is 80 443 631 1883 8080 8123 9100 22");

    ok(fake_neighbours_probes() == 2 * CAP_NEIGHBOURS_PORTS_COUNT, "two hosts answered: sixteen checks, no more");
    int gate = 1, fixed = 1, timeout = 1;
    for (size_t index = 0; index < fake_neighbours_probes(); index++) {
        uint32_t address = fake_neighbours_probe_address(index);
        gate = gate && (address == ADDRESS(192, 168, 1, 1) || address == ADDRESS(192, 168, 1, 77));
        fixed = fixed && fake_neighbours_probe_port(index) == list[index % CAP_NEIGHBOURS_PORTS_COUNT];
        timeout = timeout && fake_neighbours_probe_timeout(index) == 400;
    }
    ok(gate, "a port is checked only on a host that answered ARP: the one that did not is never tried");
    ok(fixed, "each host's ports are tried in the list's order, one at a time");
    ok(timeout, "each check waits 400 ms at most");
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(id, 0, &entry, OWNER) == 1 && entry.ports_checked && entry.open_ports == (1u << 0 | 1u << 7),
       "the gateway's ports 80 and 22 read as bits 0 and 7");
    ok(cap_neighbours_read(id, 1, &entry, OWNER) == 1 && entry.ports_checked && entry.open_ports == (1u << 3),
       "the other's port 1883 reads as bit 3");
    ok(status().ports_unchecked == 0 && status().end == CAP_NEIGHBOURS_END_DONE && status().check_ports, "all checked, done");
    ok(fake_neighbours_lock_depth() == 0, "every lock was released");
}

static void ports_not_asked(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 1), 80);
    int32_t id = sweep(false);
    cap_neighbours_entry_t entry;
    ok(fake_neighbours_probes() == 0, "a sweep not asked to check ports makes no connection");
    ok(cap_neighbours_read(id, 0, &entry, OWNER) == 1 && !entry.ports_checked && entry.open_ports == 0 &&
           !status().check_ports, "and says the ports were not checked");
}

/* ------------------------------------------------------------------------------------- pacing, deadline -- */

static void pacing(void)
{
    interface(OWN, MASK24);
    uint32_t started_ms = fake_neighbours_now();
    sweep(false);
    uint32_t elapsed = fake_neighbours_now() - started_ms;
    int spaced = 1;
    for (size_t index = 1; index < fake_neighbours_asks(); index++)
        if (fake_neighbours_ask_time(index) - fake_neighbours_ask_time(index - 1) < 50) spaced = 0;
    ok(spaced, "two requests are at least 50 ms apart");
    ok(fake_neighbours_ask_time(8) - fake_neighbours_ask_time(7) >= 550,
       "a batch of eight is waited out for 500 ms before the next begins");
    ok(elapsed >= 25000 && elapsed <= 35000, "a /24 takes about 30 s");
    ok(status().elapsed_ms == elapsed, "and the status says so");
}

static void stall_once(uint32_t now_ms)
{
    static int stalled;
    (void) now_ms;
    if (!stalled++) fake_neighbours_advance(59000);   /* the stack stops answering for a minute */
}

/* The deadline in the ask phase: the addresses not asked are counted, the sweep says deadline. */
static void deadline_asking(void)
{
    interface(OWN, MASK24);
    fake_neighbours_on_sleep(stall_once);
    sweep(true);
    cap_neighbours_status_t now = status();
    ok(now.end == CAP_NEIGHBOURS_END_DEADLINE && now.state == CAP_NEIGHBOURS_STATE_ENDED, "it ends by the deadline");
    ok(now.asked < now.total && now.total - now.asked > 200, "the addresses not asked are counted: total less asked");
    ok(now.elapsed_ms >= CAP_NEIGHBOURS_DEADLINE_MS && now.elapsed_ms < CAP_NEIGHBOURS_DEADLINE_MS + 600, "within 60 s and a slice");
}

/* The deadline in the port phase: 64 hosts, every port filtered, so every check costs its 400 ms. */
static void deadline_ports(void)
{
    interface(OWN, MASK24);
    for (unsigned host = 1; host <= 64; host++) fake_neighbours_host(ADDRESS(192, 168, 1, 100 + host), MAC_VENDOR);
    fake_neighbours_filtered(true);
    int32_t id = sweep(true);
    cap_neighbours_status_t now = status();
    ok(now.end == CAP_NEIGHBOURS_END_DEADLINE && now.asked == now.total, "every address was asked, then the deadline ended it");
    ok(now.kept == 64 && now.ports_unchecked > 0 && now.ports_unchecked < 64, "the hosts not fully checked are counted");
    ok(now.elapsed_ms >= CAP_NEIGHBOURS_DEADLINE_MS && now.elapsed_ms < CAP_NEIGHBOURS_DEADLINE_MS + 1000, "at 60 s");
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(id, 0, &entry, OWNER) == 1 && entry.ports_checked, "a host that was reached says so");
    ok(cap_neighbours_read(id, 63, &entry, OWNER) == 1 && !entry.ports_checked, "one that was not, says that");
}

/* The deadline before the ports phase begins leaves every kept host unchecked. */
static void deadline_before_ports(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_host(ADDRESS(192, 168, 1, 2), MAC_VENDOR);
    fake_neighbours_on_sleep(stall_once);
    sweep(true);
    ok(status().end == CAP_NEIGHBOURS_END_DEADLINE && status().ports_unchecked == status().kept, "ports never reached: every kept host is unchecked");
    ok(fake_neighbours_probes() == 0, "and none was tried");
}

/* ----------------------------------------------------------------------- stop, link lost, budget, cooldown -- */

static int32_t s_sweep_id;
static uint32_t s_hook_began;

static void stop_after_a_second(uint32_t now_ms)
{
    if (now_ms - s_hook_began >= 1000) cap_neighbours_stop(s_sweep_id, OWNER);
}

static void stop_and_release(void)
{
    interface(OWN, MASK24);
    s_hook_began = fake_neighbours_now();
    s_sweep_id = start(false);
    ok(status().state == CAP_NEIGHBOURS_STATE_RUNNING, "a launched sweep is running");
    ok(cap_neighbours_stop(s_sweep_id, "intruder") == CAP_NEIGHBOURS_ERR_DENIED, "another owner cannot stop it");
    fake_neighbours_on_sleep(stop_after_a_second);
    fake_neighbours_run();
    cap_neighbours_status_t now = status();
    ok(now.end == CAP_NEIGHBOURS_END_STOPPED && now.state == CAP_NEIGHBOURS_STATE_ENDED, "it ends stopped");
    ok(now.elapsed_ms >= 1000 && now.elapsed_ms < 1500 && now.asked < now.total, "within about half a second of the stop");
    ok(fake_neighbours_lock_depth() == 0, "every lock was released");
}

static void release_stops(uint32_t now_ms)
{
    if (now_ms - s_hook_began >= 500) cap_neighbours_release_owner(OWNER);
}

static void release_owner(void)
{
    interface(OWN, MASK24);
    s_hook_began = fake_neighbours_now();
    ok(start(false) > 0, "starts");
    ok(cap_neighbours_release_owner("intruder") == 0, "another owner's release stops nothing");
    fake_neighbours_on_sleep(release_stops);
    fake_neighbours_run();
    ok(status().end == CAP_NEIGHBOURS_END_STOPPED, "the owner's release stops its sweep");
    ok(cap_neighbours_release_owner(OWNER) == 0, "and a second release stops nothing");
}

static void change_address(uint32_t now_ms)
{
    if (now_ms - s_hook_began >= 1000) interface(ADDRESS(192, 168, 1, 21), MASK24);
}

static void link_lost_by_address(void)
{
    interface(OWN, MASK24);
    s_hook_began = fake_neighbours_now();
    ok(start(false) > 0, "starts");
    fake_neighbours_on_sleep(change_address);
    fake_neighbours_run();
    ok(status().end == CAP_NEIGHBOURS_END_LINK_LOST && status().asked < status().total, "a new address ends it link-lost");
}

static void drop_link(uint32_t now_ms)
{
    if (now_ms - s_hook_began >= 1000) fake_neighbours_ask_fails(true);
}

static void link_lost_by_sending(void)
{
    interface(OWN, MASK24);
    s_hook_began = fake_neighbours_now();
    ok(start(false) > 0, "starts");
    fake_neighbours_on_sleep(drop_link);
    fake_neighbours_run();
    ok(status().end == CAP_NEIGHBOURS_END_LINK_LOST, "an interface that stops sending ends it link-lost");
}

static void cooldown_and_budget(void)
{
    interface(OWN, MASK24);
    for (unsigned round = 0; round < CAP_NEIGHBOURS_SWEEPS_MAX; round++) {
        char line[80];
        snprintf(line, sizeof line, "sweep %u starts", round + 1);
        ok(start(false) > 0, line);
        fake_neighbours_run();
        ok(status().sweeps_left == CAP_NEIGHBOURS_SWEEPS_MAX - round - 1, "the budget counts down");
        if (round + 1 == CAP_NEIGHBOURS_SWEEPS_MAX) break;
        ok(status().cooldown_ms == CAP_NEIGHBOURS_COOLDOWN_MS, "straight after its end, the status says 5 minutes");
        ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_COOLDOWN, "and a new sweep is cooldown");
        fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS - 1);
        ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_COOLDOWN && status().cooldown_ms == 1,
           "one millisecond short, still cooldown");
        fake_neighbours_advance(1);
        ok(status().cooldown_ms == 0, "then none is left");
    }
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_BUDGET, "a seventh sweep is budget, not cooldown, straight after the sixth");
    fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_BUDGET, "and when the cooldown has passed");
    fake_neighbours_advance(86400000u);
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_BUDGET, "and a day later still");
    ok(status().sweeps_left == 0, "none left");
}

static void cooldown_after_stop(void)
{
    interface(OWN, MASK24);
    s_hook_began = fake_neighbours_now();
    s_sweep_id = start(false);
    fake_neighbours_on_sleep(stop_after_a_second);
    fake_neighbours_run();
    ok(status().end == CAP_NEIGHBOURS_END_STOPPED, "stopped");
    ok(refused(false, OWNER) == CAP_NEIGHBOURS_ERR_COOLDOWN, "a stopped sweep cools down too");
}

/* ---------------------------------------------------------------------------- logs, strip, and no MAC -- */

/* stderr, captured: a MAC address in any form must not be in it. */
static char s_log[16384];

static void capture_begin(void)
{
    fflush(stderr);
    FILE *capture = tmpfile();
    dup2(fileno(capture), STDERR_FILENO);
}

static void capture_end(void)
{
    fflush(stderr);
    lseek(STDERR_FILENO, 0, SEEK_SET);
    ssize_t got = read(STDERR_FILENO, s_log, sizeof s_log - 1);
    s_log[got > 0 ? got : 0] = '\0';
}

static int mentions_mac(const char *text, const uint8_t mac[6])
{
    char variants[4][24];
    snprintf(variants[0], sizeof variants[0], "%02x:%02x:%02x", mac[0], mac[1], mac[2]);
    snprintf(variants[1], sizeof variants[1], "%02X:%02X:%02X", mac[0], mac[1], mac[2]);
    snprintf(variants[2], sizeof variants[2], "%02x-%02x-%02x", mac[0], mac[1], mac[2]);
    snprintf(variants[3], sizeof variants[3], "%02x%02x%02x", mac[0], mac[1], mac[2]);
    for (size_t index = 0; index < 4; index++)
        if (strstr(text, variants[index])) return 1;
    return 0;
}

static void audit_and_strip(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 77), MAC_VENDOR);
    fake_neighbours_host(ADDRESS(192, 168, 1, 78), MAC_RANDOM);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 77), 80);
    fake_control_forget_notes();
    host_log_level = ESP_LOG_VERBOSE;   /* every level: a MAC at any of them is a leak */
    capture_begin();
    int32_t id = sweep(true);
    interface(OWN, ADDRESS(255, 255, 254, 0));
    refused(false, OWNER);
    capture_end();
    ok(strstr(s_log, "sweep 1 begins <Redact>192.168.1.0/24</Redact> for script: 253 addresses, ports yes") != NULL, "one log line at the begin: run id, subnet, owner");
    ok(strstr(s_log, "sweep 1 ended done <Redact>192.168.1.0/24</Redact>: asked 253 of 253, answered 2, kept 2, dropped 0, ports unchecked 0") != NULL,
       "one at the end: the counts");
    ok(strstr(s_log, "sweep refused cooldown for script") != NULL, "one for a refusal");
    ok(!mentions_mac(s_log, MAC_VENDOR) && !mentions_mac(s_log, MAC_RANDOM), "no MAC address is in any log line");
    ok(!strstr(s_log, "192.168.1.77") && !strstr(s_log, "192.168.1.78"), "nor the address of a host");
    int lines = 0;
    for (const char *at = s_log; (at = strstr(at, "neighbours)")); at++) lines++;
    ok(lines == 3, "three lines in all for a sweep and a refusal");

    int notes = fake_control_note_count();
    ok(notes >= 5, "the console strip carries the sweep");
    ok(notes > 0 && !strcmp(fake_control_note_at(0), "scanning 192.168.1.0/24 0/253"), "it opens with the subnet and 0 of 253");
    ok(notes > 1 && !strcmp(fake_control_note_at(1), "scanning 192.168.1.0/24 64/253"), "progress every 64 addresses");
    int announced = 0, done = 0, mac_on_strip = 0;
    for (int index = 0; index < notes; index++) {
        announced += !strncmp(fake_control_note_at(index), "checking ports on 2 hosts", 25);
        done += !strcmp(fake_control_note_at(index), "scan done 192.168.1.0/24: 2 found");
        mac_on_strip += mentions_mac(fake_control_note_at(index), MAC_VENDOR) || mentions_mac(fake_control_note_at(index), MAC_RANDOM);
    }
    ok(announced == 1, "it says when the port checks begin");
    ok(done == 1, "and ends with the result");
    ok(!mac_on_strip, "no MAC address on the strip");
    (void) id;
}

static void strip_when_cut_short(void)
{
    interface(OWN, MASK24);
    fake_control_forget_notes();
    fake_neighbours_on_sleep(stall_once);
    sweep(false);
    int notes = fake_control_note_count();
    ok(notes > 0 && !strncmp(fake_control_note_at(notes - 1), "scan ended (deadline): 0 found, ", 32), "a cut-short sweep says why on the strip");
}


/* Nothing is asked or connected to after the interface moved: neither the next request nor the next port check. */
static void move_after_first_probe(uint32_t now_ms)
{
    (void) now_ms;
    if (fake_neighbours_probes() >= 1) interface(ADDRESS(10, 9, 8, 7), MASK24);
}

static void link_lost_in_ports(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_host(ADDRESS(192, 168, 1, 2), MAC_VENDOR);
    fake_neighbours_on_sleep(move_after_first_probe);
    sweep(true);
    ok(status().end == CAP_NEIGHBOURS_END_LINK_LOST, "a new address in the port phase ends it link-lost");
    ok(fake_neighbours_probes() == 1 && status().ports_unchecked == 2, "no port of the old subnet was tried after it, and both hosts are unchecked");
}

static void moved_after_ask(uint32_t now_ms)
{
    (void) now_ms;
    if (fake_neighbours_asks() == 3) interface(ADDRESS(10, 9, 8, 7), MASK24);
}

static void link_lost_between_asks(void)
{
    interface(OWN, MASK24);
    fake_neighbours_on_sleep(moved_after_ask);
    sweep(false);
    ok(status().end == CAP_NEIGHBOURS_END_LINK_LOST && fake_neighbours_asks() == 3,
       "a new address ends it before the next request, not at the next batch");
}

static void answer_fails(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_answer_fails(true);
    sweep(false);
    ok(status().end == CAP_NEIGHBOURS_END_LINK_LOST && status().answered == 0, "a stack that will not say what its table holds ends it link-lost");
}

static void release_in_own(void)
{
    static int released;
    if (!released++) cap_neighbours_release_owner(OWNER);
}

/* The owner is released while its start is still reading the interface: the sweep begins already stopped. */
static void release_during_start(void)
{
    interface(OWN, MASK24);
    fake_neighbours_on_own(release_in_own);
    ok(start(false) > 0, "the start answers");
    fake_neighbours_run();
    ok(status().end == CAP_NEIGHBOURS_END_STOPPED && status().asked == 0, "and the sweep ends stopped before it asked anything");
}

static void subnet_wrap(void)
{
    interface(ADDRESS(255, 255, 255, 255), ADDRESS(255, 255, 255, 255));
    sweep(false);
    ok(fake_neighbours_asks() == 0 && status().end == CAP_NEIGHBOURS_END_DONE, "a /32 at the top of the address space asks nothing");
    fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS);
    interface(ADDRESS(255, 255, 255, 254), ADDRESS(255, 255, 255, 254));
    sweep(false);
    ok(fake_neighbours_asks() == 0 && status().end == CAP_NEIGHBOURS_END_DONE, "so does a /31");
    fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS);
    interface(ADDRESS(255, 255, 255, 5), MASK24);
    sweep(false);
    ok(fake_neighbours_asks() == 253 && fake_neighbours_ask_address(252) == ADDRESS(255, 255, 255, 254), "a /24 at the top ends at .254 and stops");
}

/* A failed start leaves the earlier sweep's results as they were; a new sweep's entries carry nothing of the old ones. */
static void table_kept_and_clean(void)
{
    interface(OWN, MASK24);
    fake_neighbours_host(ADDRESS(192, 168, 1, 1), MAC_VENDOR);
    fake_neighbours_open_port(ADDRESS(192, 168, 1, 1), 80);
    int32_t first = sweep(true);
    cap_neighbours_entry_t entry;
    ok(cap_neighbours_read(first, 0, &entry, OWNER) == 1 && entry.open_ports == 1, "the first sweep found port 80");
    fake_neighbours_advance(CAP_NEIGHBOURS_COOLDOWN_MS);
    fake_neighbours_launch_fails(true);
    ok(start(false) == CAP_NEIGHBOURS_ERR_NO_MEMORY, "a start that cannot launch is refused");
    fake_neighbours_launch_fails(false);
    ok(status().sweep == first && status().state == CAP_NEIGHBOURS_STATE_ENDED && status().kept == 1 &&
           cap_neighbours_read(first, 0, &entry, OWNER) == 1 && entry.ipv4 == ADDRESS(192, 168, 1, 1) && entry.open_ports == 1,
       "and the first sweep's results are as they were");
    int32_t second = sweep(false);
    ok(second == first + 1 && cap_neighbours_read(second, 0, &entry, OWNER) == 1 && !entry.ports_checked && entry.open_ports == 0,
       "a sweep that did not ask for ports lists the host with none, whatever the sweep before found");
}

/* The same refusal again within 5 s is counted, not written; a later one says how many it skipped. */
static void refusal_log_limited(void)
{
    interface(OWN, MASK24);
    ok(start(false) > 0, "starts");
    host_log_level = ESP_LOG_VERBOSE;
    capture_begin();
    for (int round = 0; round < 3; round++) refused(false, OWNER);
    fake_neighbours_advance(5000);
    refused(false, OWNER);
    capture_end();
    int lines = 0;
    for (const char *at = s_log; (at = strstr(at, "sweep refused busy for script")); at++) lines++;
    ok(lines == 2, "four busy refusals in two bursts write two lines");
    ok(strstr(s_log, "sweep refused busy 2 more times") != NULL, "and the second says it skipped two");
}

/* ------------------------------------------------------------------------------------------------ main -- */

typedef struct {
    const char *name;
    void (*run)(void);
} case_t;

static const case_t CASES[] = {
    {"subnet_24", subnet_24},
    {"subnet_narrower", subnet_narrower},
    {"subnet_unaligned", subnet_unaligned},
    {"subnet_30", subnet_30},
    {"subnet_tiny", subnet_tiny},
    {"subnet_single", subnet_single},
    {"runs_at_launch", runs_at_launch},
    {"refusals", refusals},
    {"error_names", error_names},
    {"table_and_owner", table_and_owner},
    {"table_cap", table_cap},
    {"table_replaced", table_replaced},
    {"ports", ports},
    {"ports_not_asked", ports_not_asked},
    {"pacing", pacing},
    {"deadline_asking", deadline_asking},
    {"deadline_ports", deadline_ports},
    {"deadline_before_ports", deadline_before_ports},
    {"stop_and_release", stop_and_release},
    {"release_owner", release_owner},
    {"link_lost_by_address", link_lost_by_address},
    {"link_lost_by_sending", link_lost_by_sending},
    {"cooldown_and_budget", cooldown_and_budget},
    {"cooldown_after_stop", cooldown_after_stop},
    {"audit_and_strip", audit_and_strip},
    {"refusal_log_limited", refusal_log_limited},
    {"link_lost_in_ports", link_lost_in_ports},
    {"link_lost_between_asks", link_lost_between_asks},
    {"answer_fails", answer_fails},
    {"release_during_start", release_during_start},
    {"subnet_wrap", subnet_wrap},
    {"table_kept_and_clean", table_kept_and_clean},
    {"strip_when_cut_short", strip_when_cut_short},
};

/* One case in a process of its own: the core's state is the image's. Its failures are its exit status. */
static int run_case(const case_t *item)
{
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        fake_neighbours_reset();
        fake_control_forget_notes();
        item->run();
        fflush(stdout);
        _exit(fails ? 1 : 0);
    }
    int wait_status = 0;
    waitpid(child, &wait_status, 0);
    int failed = !WIFEXITED(wait_status) || WEXITSTATUS(wait_status) != 0;
    if (failed) printf("  FAIL  case %s\n", item->name);
    return failed;
}

int main(int count, char **arguments)
{
    int failed = 0, ran = 0;
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        if (count > 1 && strcmp(arguments[1], CASES[index].name)) continue;
        failed += run_case(&CASES[index]);
        ran++;
    }
    printf("%d cases, %d failed\n", ran, failed);
    (void) checks;
    return failed || !ran ? 1 : 0;
}
