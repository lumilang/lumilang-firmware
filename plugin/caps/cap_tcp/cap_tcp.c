/*
 * The `tcp` capability.
 *
 * It owns bringing the stack up, which is why `ssdp` requires it even though
 * SSDP is UDP: what a plugin actually depends on is "there is an IP stack
 * running and I may open a socket", and this is the capability that promises
 * it. Naming that dependency in a manifest is what keeps lwip out of an image
 * whose plugins do not touch the network — the measurement in plugin/DESIGN.md
 * only means anything because a set really can be built without this.
 */
/* @req PLG-3 */
#include "cap_tcp.h"

#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_netif.h"

static const char *TAG = "cap.tcp";
static bool s_up;

esp_err_t cap_tcp_up(void)
{
    if (s_up) {
        return ESP_OK;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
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

void cap_tcp_close(int fd)
{
    if (fd >= 0) {
        close(fd);
    }
}
