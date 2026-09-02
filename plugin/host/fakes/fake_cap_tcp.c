/* @req PLG-21
 *
 * The `tcp` capability's double.
 *
 * @mirrors plugin/caps/cap_tcp/cap_tcp.c
 *   cap_tcp_up       idempotent; once it has answered ESP_OK it keeps doing so
 *   cap_tcp_connect  brings the stack up itself; -1 for every failure -
 *                    unresolvable name, no socket, refused connection - and a
 *                    non-negative descriptor otherwise
 *   cap_tcp_probe    brings the stack up itself; the round trip in
 *                    milliseconds, 0 for an immediate connect, and -1 for
 *                    every failure. Three different failures share one -1 on
 *                    purpose, so a caller cannot come to depend on telling
 *                    them apart
 *   cap_tcp_close    ignores a negative descriptor
 *
 * "Brings the stack up itself" is the one that catches people. net-scan's
 * comment says the first probe brings the link up, and it is right: probe and
 * connect both call cap_tcp_up() before doing anything. A double that only
 * consulted a flag would let a plugin that never checks the link work here and
 * fail on a cold panel.
 *
 * No sockets. A port is open because a test said so, which is what makes a
 * scanner's refusals testable: the interesting cases are the targets the
 * plugin declines to probe, and those never reach this file at all.
 */
#include "cap_tcp.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_LISTEN 32

static struct { char host[64]; int port; } s_listen[MAX_LISTEN];
static int  s_nlisten;
static esp_err_t s_up_err = ESP_OK;
static bool s_up;
static int  s_probes, s_connects, s_open, s_latency;
static char s_last_host[64];
static int  s_last_port;

void fake_tcp_reset(void)
{
    s_nlisten = 0;
    s_up_err = ESP_OK;
    s_up = false;
    s_probes = s_connects = s_open = 0;
    s_latency = 0;
    s_last_host[0] = '\0';
    s_last_port = -1;
}

static bool listening(const char *host, int port)
{
    for (int i = 0; i < s_nlisten; i++) {
        if (s_listen[i].port == port
            && !strcmp(s_listen[i].host, host ? host : "")) {
            return true;
        }
    }
    return false;
}

static void record(const char *host, int port)
{
    snprintf(s_last_host, sizeof(s_last_host), "%s", host ? host : "");
    s_last_port = port;
}

esp_err_t cap_tcp_up(void)
{
    if (s_up) {
        return ESP_OK;                 /* idempotent, as the real one is */
    }
    if (s_up_err != ESP_OK) {
        return s_up_err;
    }
    s_up = true;
    return ESP_OK;
}

int cap_tcp_connect(const char *host, int port, int timeout_ms)
{
    (void) timeout_ms;
    s_connects++;
    record(host, port);
    if (cap_tcp_up() != ESP_OK || !listening(host, port)) {
        return -1;
    }
    s_open++;
    /* A number that is not a real descriptor, and is not 0, 1 or 2 either: a
     * plugin that mistook it for one and wrote to it would corrupt the
     * harness's own stdout, and that is worth making impossible. */
    return 1000 + s_connects;
}

int cap_tcp_probe(const char *host, int port, int timeout_ms)
{
    (void) timeout_ms;
    s_probes++;
    record(host, port);
    if (cap_tcp_up() != ESP_OK || !listening(host, port)) {
        return -1;
    }
    return s_latency;
}

void cap_tcp_close(int fd)
{
    if (fd >= 0) {
        s_open--;
    }
}

/* ------------------------------------------------------- what a test says */

void fake_tcp_set_up(esp_err_t err)
{
    s_up_err = err;
    if (err != ESP_OK) {
        s_up = false;               /* a link that was up and is now refused */
    }
}

void fake_tcp_listen(const char *host, int port)
{
    if (s_nlisten >= MAX_LISTEN) {
        return;
    }
    snprintf(s_listen[s_nlisten].host, sizeof(s_listen[0].host), "%s",
             host ? host : "");
    s_listen[s_nlisten].port = port;
    s_nlisten++;
}

void fake_tcp_latency(int ms)    { s_latency = ms < 0 ? 0 : ms; }
int  fake_tcp_probe_count(void)  { return s_probes; }
int  fake_tcp_connect_count(void){ return s_connects; }
int  fake_tcp_open_fds(void)     { return s_open; }
const char *fake_tcp_last_host(void) { return s_last_host[0] ? s_last_host : NULL; }
int  fake_tcp_last_port(void)    { return s_last_port; }
