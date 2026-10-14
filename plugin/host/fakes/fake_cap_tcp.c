/* @req PLG-21
 *
 * The `tcp` capability's double.
 *
 * @mirrors plugin/caps/cap_tcp/cap_tcp.c
 *   cap_tcp_up       asked every time, never latched: ESP_OK while a link
 *                    exists, ESP_ERR_INVALID_STATE when none does, and
 *                    whatever the stack said if it would not start. A yes
 *                    that becomes a no is the case that matters and the one
 *                    the real capability used to get wrong
 *   cap_tcp_resolve  brings the stack up itself; ESP_OK with an address for a
 *                    name a test said resolves, ESP_ERR_NOT_FOUND otherwise.
 *                    A name is not resolvable here because it looks like a
 *                    hostname - it is resolvable because a test said so, the
 *                    same way a port is open because a test said so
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
static struct { char host[64]; char address[20]; char then[20]; } s_name[MAX_LISTEN];
static int  s_nnames;
static esp_err_t s_up_err = ESP_OK;
static int  s_probes, s_connects, s_open, s_latency, s_ups, s_resolves;
static char s_last_host[64];
static int  s_last_port;

void fake_tcp_reset(void)
{
    s_nlisten = 0;
    s_nnames = 0;
    s_up_err = ESP_OK;
    s_probes = s_connects = s_open = s_ups = s_resolves = 0;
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
    /* No latch, because the real one no longer has one. It used to cache the
     * first ESP_OK for the life of the process, which modelled the capability
     * faithfully and modelled the bug faithfully with it: on silicon the real
     * function set its flag after esp_netif_init() and then answered ESP_OK
     * for the rest of the boot on a board that had never associated. A double
     * that keeps the latch makes every test of "the link went away" pass here
     * and fail on a panel. */
    s_ups++;
    return s_up_err;
}

esp_err_t cap_tcp_resolve(const char *host, char *out, size_t cap)
{
    if (out && cap) {
        out[0] = '\0';
    }
    if (!host || !out || cap < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    s_resolves++;
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        return up;
    }
    for (int i = 0; i < s_nnames; i++) {
        if (!strcmp(s_name[i].host, host)) {
            snprintf(out, cap, "%s", s_name[i].address);
            if (s_name[i].then[0]) {
                memcpy(s_name[i].address, s_name[i].then, sizeof s_name[i].address);
            }
            return ESP_OK;
        }
    }
    /* A host a test opened a listener on resolves to itself, so a test that
     * only says fake_tcp_listen() does not also have to say what the name
     * means. A literal address is already an address. */
    for (int i = 0; i < s_nlisten; i++) {
        if (!strcmp(s_listen[i].host, host)) {
            snprintf(out, cap, "%s", host);
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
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

/* Set it to ESP_ERR_INVALID_STATE for a panel that has not associated yet -
 * which is what a real one looks like for the first seconds of every boot,
 * and, if nobody ever types a password, forever. Set it back to ESP_OK for
 * the link arriving; the double does not remember the refusal, so a test can
 * take the network away and give it back in either order. */
void fake_tcp_set_up(esp_err_t err)
{
    s_up_err = err;
}

int fake_tcp_up_count(void) { return s_ups; }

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

void fake_tcp_rebinds(const char *host, const char *first, const char *then)
{
    if (s_nnames >= MAX_LISTEN) {
        return;
    }
    snprintf(s_name[s_nnames].host, sizeof(s_name[0].host), "%s", host ? host : "");
    snprintf(s_name[s_nnames].address, sizeof(s_name[0].address), "%s", first ? first : "");
    snprintf(s_name[s_nnames].then, sizeof(s_name[0].then), "%s", then ? then : "");
    s_nnames++;
}

void fake_tcp_resolves(const char *host, const char *addr)
{
    fake_tcp_rebinds(host, addr, NULL);
}

int  fake_tcp_resolve_count(void) { return s_resolves; }

void fake_tcp_latency(int ms)    { s_latency = ms < 0 ? 0 : ms; }
int  fake_tcp_probe_count(void)  { return s_probes; }
int  fake_tcp_connect_count(void){ return s_connects; }
int  fake_tcp_open_fds(void)     { return s_open; }
const char *fake_tcp_last_host(void) { return s_last_host[0] ? s_last_host : NULL; }
int  fake_tcp_last_port(void)    { return s_last_port; }
