/* @req PLG-3
 * @req PLG-11
 * @req PLG-55
 *
 * The four `tcp` calls that are pure POSIX on every backend this capability
 * has: `cap_tcp_resolve`, `cap_tcp_connect`, `cap_tcp_probe`,
 * `cap_tcp_close`. Split out of `cap_tcp.c` so the device build and
 * `plugin/host/real/real_cap_tcp.c` compile the same bytes instead of two
 * copies that can drift - `cap_tcp.c`'s own header already names that risk
 * for `cap_tcp_resolve()` alone ("a second getaddrinfo() somewhere else is
 * how the two drift"); PLG-55's own PR review found it had happened anyway,
 * between this file's on-device original and its host/Android twin.
 *
 * `cap_tcp_up()` is the one function NOT here, on purpose: it is the only
 * one with a platform underneath it (bringing an ESP-IDF `esp_netif` stack
 * up, versus asking the kernel via `getifaddrs(3)` on a host or a phone
 * that already has one), so it stays defined once per backend -
 * `cap_tcp.c` on the device, `real_cap_tcp.c` off it - and every function
 * here calls whichever one the link provides.
 */
#include "cap_tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "esp_log.h"

static const char *TAG = "cap.tcp";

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
        ESP_LOGW(TAG, "<Redact>%s</Redact> does not resolve", host);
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
