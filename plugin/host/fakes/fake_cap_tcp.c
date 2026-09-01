/* @req PLG-21
 * A fake of the `tcp` capability. Exactly cap_tcp's exposes list.
 *
 * No sockets. A port is open because a test said so, which is what makes a
 * scanner's refusal path testable: the interesting cases are the targets the
 * plugin declines to probe, and those never reach here at all.
 */
#include "cap_tcp.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_L 32

static struct { char host[64]; int port; } s_l[MAX_L];
static int s_nl;
static esp_err_t s_up = ESP_OK;
static int s_probes, s_connects, s_open;

void fake_tcp_reset(void)
{
    s_nl = 0;
    s_up = ESP_OK;
    s_probes = s_connects = s_open = 0;
}

static bool listening(const char *host, int port)
{
    for (int i = 0; i < s_nl; i++) {
        if (s_l[i].port == port && !strcmp(s_l[i].host, host ? host : "")) {
            return true;
        }
    }
    return false;
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_tcp_up(void) { return s_up; }

int cap_tcp_connect(const char *host, int port, int timeout_ms)
{
    (void) timeout_ms;
    s_connects++;
    if (s_up != ESP_OK || !listening(host, port)) return -1;
    s_open++;
    /* An fd number that is not a real fd, and is not 0/1/2 either: a plugin
     * that mistook it for a file descriptor and wrote to it would corrupt the
     * harness's own stdout, and that is worth making impossible. */
    return 1000 + s_connects;
}

int cap_tcp_probe(const char *host, int port, int timeout_ms)
{
    (void) timeout_ms;
    s_probes++;
    if (s_up != ESP_OK) return -1;
    return listening(host, port) ? 0 : -1;
}

void cap_tcp_close(int fd)
{
    if (fd > 1000) s_open--;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_tcp_set_up(esp_err_t err) { s_up = err; }

void fake_tcp_listen(const char *host, int port)
{
    if (s_nl >= MAX_L) return;
    snprintf(s_l[s_nl].host, sizeof(s_l[s_nl].host), "%s", host ? host : "");
    s_l[s_nl].port = port;
    s_nl++;
}

int fake_tcp_probe_count(void)   { return s_probes; }
int fake_tcp_connect_count(void) { return s_connects; }
int fake_tcp_open_fds(void)      { return s_open; }
