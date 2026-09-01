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
static bool s_up;

#ifdef CAP_TCP_LINK_OPENETH
/* The emulator's link. QEMU's PHY negotiates instantly and openeth carries no
 * eFuse MAC of its own, which are the two places a copy of the usual Ethernet
 * bring-up goes wrong. */
static esp_err_t link_up(void)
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
    err = esp_eth_start(eth);
    if (err != ESP_OK) {
        return err;
    }
    /* A capability that returned before the lease arrived would hand every
     * caller a socket with no route and no way to tell why. */
    esp_netif_ip_info_t ip = {0};
    for (int i = 0; i < 100; i++) {
        if (esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr) {
            /* Protocol, not diagnostics. Anything the host parses goes through
             * printf: the log level is a knob an operator turns, and a marker
             * that disappears when someone turns it down is a marker the harness
             * cannot rely on. */
            printf("@@LINK " IPSTR " gw " IPSTR "\n",
                   IP2STR(&ip.ip), IP2STR(&ip.gw));
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGW(TAG, "link came up but no address was leased");
    return ESP_ERR_TIMEOUT;
}
#endif

esp_err_t cap_tcp_up(void)
{
    if (s_up) {
        return ESP_OK;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
#ifdef CAP_TCP_LINK_OPENETH
    err = link_up();
    if (err != ESP_OK) {
        return err;
    }
#endif
    s_up = true;
    return ESP_OK;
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
