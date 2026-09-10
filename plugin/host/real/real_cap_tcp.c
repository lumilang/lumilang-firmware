/* @req PLG-21
 * @req PLG-55
 *
 * The `tcp` capability's `cap_tcp_up()`, off the ESP32: a Linux host on
 * request (`harness.py --net=real`), a phone by default (`android/mkapk.py`).
 *
 * plugin/host/fakes/fake_cap_tcp.c states the bound this file exists to
 * remove, the same way plugin/host/real/real_cap_wasm.c's header does for
 * `wasm`: the fake never opens a socket, so a host test of a plugin built on
 * this capability can check the plugin's own call sequence and nothing about
 * a real connect, a real timeout or a real DNS answer. Both are wanted and
 * they are different tools; `--net` picks, the way `--wasm` already does.
 *
 * `cap_tcp_resolve()`/`_connect()`/`_probe()`/`_close()` are NOT here: they
 * are pure POSIX with nothing device-specific in them, so
 * `plugin/caps/cap_tcp/tcp_posix.c` carries one copy for both the device
 * build and this one (`compose()` in `plugin/host/harness.py` adds it
 * alongside this file whenever `--net=real` picks `cap_tcp`) - a review of
 * this file's first draft found it had silently drifted from
 * `cap_tcp.c`'s bytes, which is exactly the risk `tcp_posix.c` closes.
 *
 * @shares plugin/caps/cap_tcp/tcp_posix.c
 *
 * @mirrors plugin/caps/cap_tcp/cap_tcp.c
 *   cap_tcp_up   an interface holds a routable, non-loopback address
 *
 * What is NOT mirrored is cap_tcp.c's own job: bringing a stack up. On the
 * device this capability owns esp_netif_init() and, in QEMU, installing the
 * OpenCores MAC and waiting for a DHCP lease - there is no stack to bring up
 * here, on a host or a phone, because the kernel already did it before this
 * process existed. So `cap_tcp_up()` reduces to the second half of the
 * device's function: asking whether an interface holds an address, every
 * time, uncached, for the identical reason cap_tcp.c's own header gives - a
 * yes can become a no and a capability that remembers the yes hands a caller
 * a socket with no route.
 *
 * getifaddrs(3) is POSIX and present on both targets `--net=real` reaches:
 * glibc on the harness's own x86-64, and bionic on a phone since API 24 -
 * the floor android/mkapk.py already builds against (ANDROID_API). Nothing
 * here is Android-specific; this file is the same translation unit on both.
 */
#include "cap_tcp.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "cap.tcp.real";

/* -1 until the first answer, so "there is no link" at process start is
 * recorded too - same reasoning as cap_tcp.c's s_reported. */
static int s_reported = -1;
static bool s_announced;

/* Does this one interface hold a non-zero IPv4 address? IPv4 only, on
 * purpose and not an oversight: tcp_posix.c's cap_tcp_resolve/connect/probe
 * all hard-code AF_INET (cap_tcp.h's own contract - "a dotted-quad address"),
 * and the device's own holds_an_address() in cap_tcp.c only ever reads an
 * IPv4 esp_netif_ip_info_t. An interface holding only an IPv6 address is not
 * one this capability can actually reach: reporting "up" for it would be the
 * exact "socket with no route" failure this file's own header says
 * cap_tcp_up() exists to prevent - an earlier version of this function
 * accepted IPv6-only interfaces here, which a network with no IPv4 route
 * (an IPv6-only/NAT64 phone network, among this file's two real targets)
 * would have turned into exactly that failure. Split out of any_address()
 * below so the family check is its own small function rather than a second
 * level of nesting in the loop that walks the list (complexcheck:
 * any_address() alone was CCN 16, over the CCN-15 gate). */
static bool ifa_address(const struct ifaddrs *p, char *addr_out, size_t addr_cap)
{
    if (p->ifa_addr->sa_family != AF_INET) {
        return false;
    }
    const struct sockaddr_in *sin = (const struct sockaddr_in *) p->ifa_addr;
    if (sin->sin_addr.s_addr == 0) {
        return false;
    }
    if (addr_out) {
        inet_ntop(AF_INET, &sin->sin_addr, addr_out, addr_cap);
    }
    return true;
}

/* Any interface that is up, is not loopback, and holds a non-zero IPv4
 * address. Any interface counts, same as cap_tcp.c's any_address(): the
 * question is "can a socket go anywhere", not which link it goes over.
 *
 * if_name_out is copied into, not pointed into getifaddrs()'s own storage:
 * an earlier version of this function returned a `char *` aliasing
 * `ifa_name` and freeifaddrs() below freed it out from under every caller,
 * on the way to becoming a use-after-free the first time a phone's
 * allocator (scudo) poisoned the chunk rather than leaving it readable by
 * accident, the way glibc usually does. addr_out was always copied via
 * inet_ntop(); if_name_out is the same shape now. */
static bool any_address(char *addr_out, size_t addr_cap,
                        char *if_name_out, size_t if_name_cap)
{
    struct ifaddrs *all = NULL;
    if (getifaddrs(&all) != 0) {
        return false;
    }
    bool found = false;
    for (struct ifaddrs *p = all; p && !found; p = p->ifa_next) {
        if (!p->ifa_addr || !(p->ifa_flags & IFF_UP)
            || (p->ifa_flags & IFF_LOOPBACK)) {
            continue;
        }
        found = ifa_address(p, addr_out, addr_cap);
        if (found && if_name_out && p->ifa_name) {
            snprintf(if_name_out, if_name_cap, "%s", p->ifa_name);
        }
    }
    freeifaddrs(all);
    return found;
}

esp_err_t cap_tcp_up(void)
{
    char addr[INET_ADDRSTRLEN] = {0};
    char ifname[IF_NAMESIZE] = {0};
    bool up = any_address(addr, sizeof(addr), ifname, sizeof(ifname));

    /* ifname is a fixed buffer, never NULL - empty ("") is what "no name
     * came back" looks like now, the same as addr already worked. */
    if (ifname[0] == '\0') {
        snprintf(ifname, sizeof(ifname), "?");
    }
    if ((int) up != s_reported) {
        s_reported = up;
        if (up) {
            ESP_LOGI(TAG, "net link=up addr=%s if=%s", addr, ifname);
        } else {
            ESP_LOGW(TAG, "net link=none addr=0.0.0.0");
        }
    }
    if (up && !s_announced) {
        s_announced = true;
        printf("@@LINK %s on %s\n", addr, ifname);
    }
    return up ? ESP_OK : ESP_ERR_INVALID_STATE;
}
