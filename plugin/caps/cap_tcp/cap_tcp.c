/*
 * The `tcp` capability.
 *
 * It owns bringing the stack up, which is why `ssdp` requires it even though
 * SSDP is UDP: what a plugin actually depends on is "there is an IP stack
 * running and I may open a socket", and this is the capability that promises
 * it. Naming that dependency in a manifest is what keeps lwip out of an image
 * whose plugins do not touch the network — the measurement in plugin/DESIGN.md
 * only means anything because a set really can be built without this.
 *
 * "The stack is up" was doing less than it sounded like: esp_netif_init()
 * initialises lwIP and brings up no interface, so every socket call below
 * failed with no route and looked like an empty network. On silicon the link
 * is Wi-Fi and someone else's business. In the emulator there is no Wi-Fi at
 * all - Espressif's QEMU models none - and the machine's OpenCores MAC is the
 * only link there is, so a set composed with PLUG_LINK=openeth brings that up
 * here and waits for a lease before it promises anything.
 *
 * And then it was doing less than *that* sounded like, on the only build that
 * matters to a person holding a panel. The wait for a real address lived
 * inside the openeth block, so on silicon - where that block is compiled out
 * entirely - cap_tcp_up() initialised the stack, set a flag and answered
 * ESP_OK on a board that had never associated. The flag latched, so it never
 * looked again once Wi-Fi did come up. What a caller got was a socket with no
 * route, reported as whatever esp_http_client made of it.
 *
 * So the two questions are now separated. Bringing the stack up is genuinely
 * once and stays cached. Whether a link exists is asked on every call, of
 * every interface, on every build, and answered from the addresses the
 * interfaces actually hold.
 */
/* @req PLG-3 */
/* @req PLG-11 */
#include "cap_tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>

#include <stdio.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef CAP_TCP_LINK_OPENETH
#include "esp_eth.h"
#include "esp_eth_mac_openeth.h"
#endif

static const char *TAG = "cap.tcp";

/* ---------------------------------------------------------- the net record
 *
 * One line per step of getting a byte off this board, written so that a person
 * reading a serial log and a program reading an MQTT topic can both use it:
 *
 *     net <step>=<outcome> [key=value ...]
 *
 * Grep for " net " and every one of them is there, in order, with the elapsed
 * milliseconds of the step that produced it. The reason they exist is narrow
 * and worth writing down: nothing in this capability layer said anything at
 * all on a board. cap_https.c had one log line and cap_tcp.c had two, one of
 * which is inside the openeth block and so never runs on silicon. A panel that
 * could not reach the store emitted a single collapsed sentence, which is
 * exactly the ambiguity these records exist to break.
 *
 * They are ESP_LOGI/W rather than printf on purpose, because a log transport
 * hooks esp_log_set_vprintf() and never sees a printf. @@LINK stays a printf
 * for the opposite reason: the harness parses it and a log level must not be
 * able to switch it off. The two overlap by one fact and that is acceptable.
 *
 * Not behind a flag. The board that has to talk is the one that is failing,
 * and nobody gets to rebuild it first.
 */

/* Two flags, not one, and that is the whole fix. s_stack is the part that is
 * genuinely once; s_announced only keeps the @@LINK marker from repeating.
 * Neither of them caches the answer to "is there a link", which is the
 * question that used to latch. */
static bool s_stack;
static bool s_announced;
/* -1 until the first answer, so the first observation is always recorded -
 * including "there is no link", which is the interesting one at boot. */
static int  s_reported = -1;
#ifdef CAP_TCP_LINK_OPENETH
static bool s_link;
#endif

#ifdef CAP_TCP_LINK_OPENETH
/* The emulator's link. QEMU's PHY negotiates instantly and openeth carries no
 * eFuse MAC of its own, which are the two places a copy of the usual Ethernet
 * bring-up goes wrong. */
static esp_err_t link_start(void)
{
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&cfg);
    if (!netif) {
        return ESP_FAIL;
    }
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.autonego_timeout_ms = 100;
    phy_cfg.reset_gpio_num = -1;

    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_dp83848(&phy_cfg);
    if (!mac || !phy) {
        return ESP_FAIL;
    }
    esp_eth_handle_t eth = NULL;
    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_err_t err = esp_eth_driver_install(&eth_cfg, &eth);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t addr[6] = { 0x02, 0x00, 0x00, 0x12, 0x34, 0x57 };
    esp_eth_ioctl(eth, ETH_CMD_S_MAC_ADDR, addr);
    err = esp_netif_attach(netif, esp_eth_new_netif_glue(eth));
    if (err != ESP_OK) {
        return err;
    }
    return esp_eth_start(eth);
}
#endif

/* Does this interface hold a routable address?
 *
 * Run by esp_netif_find_if() inside the TCP/IP task. esp_netif_get_ip_info()
 * reads esp_netif->lwip_netif directly in IDF v5.5 - no IPC of its own - so
 * calling it from here is a plain read and not a re-entry. (Where an esp_netif
 * call does use the IPC, esp_netif_lwip_ipc_call_msg() checks
 * sys_thread_tcpip(LWIP_CORE_LOCK_QUERY_HOLDER) and runs it locally rather
 * than deadlocking, so this stays safe if that implementation changes.)
 *
 * Zero is the answer that matters. A netif exists from the moment the driver
 * is created and carries 0.0.0.0 until DHCP or a static configuration gives it
 * something, and a socket opened against 0.0.0.0 fails with no route - which
 * is exactly the failure this capability existed to stop a caller from seeing.
 */
static bool holds_an_address(esp_netif_t *netif, void *ctx)
{
    (void) ctx;
    esp_netif_ip_info_t ip = {0};
    return esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0;
}

/* esp_netif_find_if() rather than esp_netif_next(): the latter is deprecated
 * in v5.5 in favour of esp_netif_next_unsafe(), which iterates without holding
 * the list - correct only for a caller that owns every interface, which a
 * capability shared by a whole image does not. find_if runs the predicate in
 * the TCP/IP context, so the list cannot change underneath it. Any interface
 * counts: the panel's is Wi-Fi and the bench's is openeth, and the question
 * "can a socket go anywhere" does not care which. */
static bool any_address(void)
{
    esp_netif_ip_info_t ip = {0};
    esp_netif_t *netif = esp_netif_find_if(holds_an_address, NULL);
    if (!netif) {
        return false;
    }
    /* Protocol, not diagnostics. Anything the host parses goes through printf:
     * the log level is a knob an operator turns, and a marker that disappears
     * when someone turns it down is a marker the harness cannot rely on.
     *
     * Printed once per boot, the first time an address is actually seen, which
     * is later than the old openeth-only site and true on silicon as well - so
     * a serial log from a real panel says when the link arrived. */
    if (!s_announced && esp_netif_get_ip_info(netif, &ip) == ESP_OK) {
        const char *who = esp_netif_get_desc(netif);
        s_announced = true;
        printf("@@LINK " IPSTR " gw " IPSTR " on %s\n",
               IP2STR(&ip.ip), IP2STR(&ip.gw), who ? who : "?");
    }
    return true;
}

esp_err_t cap_tcp_up(void)
{
    /* The stack is genuinely a once. The link is not, and conflating the two
     * is the bug this function used to have: it set s_up after esp_netif_init()
     * and then answered ESP_OK for the rest of the boot on a board that had
     * never associated. plug_start_all() runs before panel_wifi_start(), and
     * the association callback lands later still, so the very first fetch of
     * every boot asked the question in the one window where the old answer was
     * wrong - and every later fetch inherited the latched yes.
     */
    if (!s_stack) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return err;
        }
        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return err;
        }
        s_stack = true;
    }

#ifdef CAP_TCP_LINK_OPENETH
    /* The emulator has no Wi-Fi and nobody else brings its link up, so this
     * capability does. Installing the driver is a once - a second call would
     * create a second netif - and it stays cached even when the wait below
     * times out, because the driver is installed either way. */
    if (!s_link) {
        esp_err_t err = link_start();
        if (err != ESP_OK) {
            return err;
        }
        s_link = true;
        /* SLIRP leases in a few hundred milliseconds. Waiting here rather than
         * returning "not yet" keeps the bench's first caller working the way it
         * always has; on silicon the equivalent wait belongs to whoever owns
         * the radio, and this capability just answers honestly meanwhile. */
        for (int i = 0; i < 100 && !any_address(); i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
#endif

    /* Asked every time, and deliberately not cached. A yes can become a no -
     * an AP goes away, a lease expires - and a capability that remembers the
     * yes hands the next caller a socket with no route and no way to tell why.
     */
    bool up = any_address();

    /* Recorded on change rather than on every call. cap_tcp_connect() and
     * cap_tcp_probe() both come through here, and net-scan sweeping sixty
     * addresses would otherwise write sixty identical lines and bury the one
     * that matters. What a reader wants is the transition and its timestamp -
     * "at 41 s this board had no address and at 47 s it had 192.168.1.34" is
     * the whole question of whether the panel was ever on the network. */
    if ((int) up != s_reported) {
        s_reported = up;
        if (up) {
            esp_netif_ip_info_t ip = {0};
            esp_netif_t *n = esp_netif_find_if(holds_an_address, NULL);
            if (n && esp_netif_get_ip_info(n, &ip) == ESP_OK) {
                const char *who = esp_netif_get_desc(n);
                ESP_LOGI(TAG, "net link=up addr=" IPSTR " gw=" IPSTR " if=%s",
                         IP2STR(&ip.ip), IP2STR(&ip.gw), who ? who : "?");
            }
        } else {
            ESP_LOGW(TAG, "net link=none addr=0.0.0.0");
        }
    }
    return up ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* The name, on its own, because "the name does not resolve" and "the address
 * it resolves to is not one this network can reach" are different faults and
 * a capability that only ever resolves-and-connects can report neither.
 *
 * It is one function and it is here rather than in cap_https because resolving
 * a name is a tcp-stack question; a second getaddrinfo() somewhere else is how
 * the two drift. Also the one thing that makes a bad DNS answer visible: the
 * address is in the record, so a resolver handing back a captive-portal IP
 * reads as exactly that instead of as a mysterious refusal. */
esp_err_t cap_tcp_resolve(const char *host, char *out, size_t cap)
{
    if (out && cap) {
        out[0] = '\0';
    }
    if (!host || !out || cap < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        return up;
    }
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return ESP_ERR_NOT_FOUND;
    }
    struct sockaddr_in *sin = (struct sockaddr_in *) res->ai_addr;
    inet_ntop(AF_INET, &sin->sin_addr, out, (socklen_t) cap);
    freeaddrinfo(res);
    return out[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}

int cap_tcp_connect(const char *host, int port, int timeout_ms)
{
    if (cap_tcp_up() != ESP_OK) {
        return -1;
    }
    char service[8];
    snprintf(service, sizeof(service), "%d", port);

    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res) {
        ESP_LOGW(TAG, "%s does not resolve", host);
        return -1;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0) {
        struct timeval tv = { .tv_sec = timeout_ms / 1000,
                              .tv_usec = (timeout_ms % 1000) * 1000 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    return fd;
}

/* A connect with the wait where the caller can see it.
 *
 * Three failures are distinguished on purpose and all three return -1: the
 * name does not resolve, the port refuses, the port does not answer within the
 * timeout. A scanner wants to tell them apart eventually; nothing in the tree
 * does yet, and inventing three return codes nobody reads is how a surface
 * gets wide before it gets used.
 */
int cap_tcp_probe(const char *host, int port, int timeout_ms)
{
    if (cap_tcp_up() != ESP_OK) {
        return -1;
    }
    char service[8];
    snprintf(service, sizeof(service), "%d", port);

    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res) {
        return -1;
    }

    int ms = -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd >= 0) {
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        struct timeval t0, t1;
        gettimeofday(&t0, NULL);
        int rc = connect(fd, res->ai_addr, res->ai_addrlen);
        if (rc == 0) {
            ms = 0;                     /* loopback, or a very close host */
        } else if (errno == EINPROGRESS) {
            fd_set w;
            FD_ZERO(&w);
            FD_SET(fd, &w);
            struct timeval tv = { .tv_sec = timeout_ms / 1000,
                                  .tv_usec = (timeout_ms % 1000) * 1000 };
            if (select(fd + 1, NULL, &w, NULL, &tv) > 0) {
                /* select() says the socket is writable for a refusal as well
                 * as for a connection. SO_ERROR is what tells them apart, and
                 * skipping it is how a scanner reports every closed port as
                 * open. */
                int err = 0;
                socklen_t len = sizeof(err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0
                    && err == 0) {
                    gettimeofday(&t1, NULL);
                    ms = (int) ((t1.tv_sec - t0.tv_sec) * 1000
                                + (t1.tv_usec - t0.tv_usec) / 1000);
                }
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    return ms;
}

void cap_tcp_close(int fd)
{
    if (fd >= 0) {
        close(fd);
    }
}
