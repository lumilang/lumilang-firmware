/* @req PLG-45
 *
 * cap_ssdp_search() against a real UDP socket on loopback.
 *
 * Compiles plugin/caps/cap_ssdp/cap_ssdp.c unchanged - the same compiled
 * function android/native/android_os.c's panel_ssdp() and every plugin that
 * discovers over SSDP call through, not a model of it - against a tiny
 * responder this file forks on the far end of 127.0.0.1. No multicast, no
 * board, no emulator:
 *
 *     cd plugin/test
 *     cc -Wall -Wextra -Werror -o test_ssdp_wire test_ssdp_wire.c \
 *        ../caps/cap_ssdp/cap_ssdp.c ../host/fakes/fake_cap_tcp.c \
 *        -I../caps/cap_ssdp/include -I../caps/cap_tcp/include \
 *        -I../host/shim -I../host/fakes \
 *        -DCAP_SSDP_ADDR='"127.0.0.1"' -DCAP_SSDP_PORT=41900
 *     ./test_ssdp_wire
 *
 * What this proves: a real, spec-shaped reply parses; a responder that
 * drops all but the last of the retried M-SEARCHes is still found; a
 * responder that answers every retry is reported once. The PR this shipped
 * in ran the middle case against the file before PLG-45's fix and recorded
 * it failing (ESP_ERR_NOT_FOUND) - a regression test is only as good as
 * having watched it fail. The send-side refusal (all 3 attempts fail) is a
 * different destination, so it is test_ssdp_send_fail.c, a sibling file,
 * rather than a fourth case here.
 */
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <unistd.h>

#include "cap_ssdp.h"
#include "esp_log.h"
#include "esp_timer.h"

/* The two globals cap_ssdp.c links against on a device (esp_log's level
 * knob, esp_timer's clock) and gets from host_shim.c in the full harness.
 * This test needs neither the FreeRTOS queue emulation nor the task
 * scheduler that the rest of host_shim.c carries, so it supplies just these
 * two rather than link the whole file. */
esp_log_level_t host_log_level = ESP_LOG_WARN;

int64_t esp_timer_get_time(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t) tv.tv_sec * 1000000 + tv.tv_usec;
}

static int checks, fails;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* reference-implementations/sonos/mock_sonos.py's ssdp_responder(): a real,
 * spec-correct reply's exact header shape - status line, CACHE-CONTROL, a
 * bare EXT:, LOCATION, SERVER, ST, USN. */
#define REAL_REPLY \
    "HTTP/1.1 200 OK\r\n" \
    "CACHE-CONTROL: max-age = 1800\r\n" \
    "EXT:\r\n" \
    "LOCATION: http://127.0.0.1:1400/xml/device_description.xml\r\n" \
    "SERVER: Linux UPnP/1.0 Sonos/60.1\r\n" \
    "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n" \
    "USN: uuid:RINCON_TEST::urn:schemas-upnp-org:device:ZonePlayer:1\r\n" \
    "\r\n"

typedef enum { REPLY_EVERY_DATAGRAM, REPLY_THIRD_DATAGRAM_ONLY } responder_mode_t;

/* A UDP responder on CAP_SSDP_PORT, run in a forked child. REPLY_THIRD_
 * DATAGRAM_ONLY drops the first two datagrams from a source and answers the
 * third, modelling the loss reference-implementations/sonos/README.md
 * measured against a real, actively-playing Sonos zone (9 of 12 solo
 * M-SEARCHes answered). Exits after `budget` datagrams so the parent's
 * waitpid() has something finite to wait for. */
static void responder(responder_mode_t mode, int budget)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(CAP_SSDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (fd < 0 || bind(fd, (struct sockaddr *) &addr, sizeof(addr)) < 0) {
        _exit(1);
    }
    int received = 0;
    while (received < budget) {
        char buf[512];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(fd, buf, sizeof(buf), 0,
                          (struct sockaddr *) &from, &fromlen);
        if (n <= 0) {
            continue;
        }
        received++;
        if (mode == REPLY_THIRD_DATAGRAM_ONLY && received < 3) {
            continue;
        }
        sendto(fd, REAL_REPLY, strlen(REAL_REPLY), 0,
               (struct sockaddr *) &from, fromlen);
    }
    close(fd);
    _exit(0);
}

static pid_t spawn_responder(responder_mode_t mode, int budget)
{
    pid_t pid = fork();
    if (pid == 0) {
        responder(mode, budget);
    }
    usleep(50 * 1000);   /* let the child bind before the parent sends */
    return pid;
}

/* cap_ssdp_search() gives up on its own deadline; the responder does not -
 * it is still waiting for its `budget`th datagram when a test is exercising
 * the very bug that means fewer than `budget` were ever sent. Reap it by
 * hand rather than block a test suite on a stuck child. */
static void reap(pid_t pid)
{
    kill(pid, SIGTERM);
    int status;
    waitpid(pid, &status, 0);
}

typedef struct {
    int  n;
    char location[192];
    char usn[128];
} hits_t;

static bool record_hit(const char *location, const char *usn, void *user)
{
    hits_t *h = user;
    h->n++;
    snprintf(h->location, sizeof(h->location), "%s", location);
    snprintf(h->usn, sizeof(h->usn), "%s", usn ? usn : "");
    return true;
}

/* Every case shares this shape: stand up a responder, run the real search
 * against it, tear the responder down. Only `mode`/`budget` and the
 * resulting assertions differ between cases. */
static esp_err_t run_search(responder_mode_t mode, int budget, hits_t *h)
{
    pid_t pid = spawn_responder(mode, budget);
    esp_err_t rc = cap_ssdp_search("ssdp:all", 500, record_hit, h);
    reap(pid);
    return rc;
}

static void case_parse_correctness(void)
{
    hits_t h = {0};
    esp_err_t rc = run_search(REPLY_EVERY_DATAGRAM, 3, &h);

    ok(rc == ESP_OK, "a real, spec-shaped reply is found");
    ok(strcmp(h.location,
              "http://127.0.0.1:1400/xml/device_description.xml") == 0,
       "LOCATION is parsed correctly");
    ok(strcmp(h.usn,
              "uuid:RINCON_TEST::urn:schemas-upnp-org:device:ZonePlayer:1")
       == 0, "USN is parsed correctly");
}

static void case_retry_recovers_loss(void)
{
    hits_t h = {0};
    esp_err_t rc = run_search(REPLY_THIRD_DATAGRAM_ONLY, 3, &h);

    ok(rc == ESP_OK,
       "a responder answering only the 3rd retried M-SEARCH is still found");
    ok(h.n == 1, "...and reported exactly once");
}

static void case_dedup_holds(void)
{
    hits_t h = {0};
    esp_err_t rc = run_search(REPLY_EVERY_DATAGRAM, 3, &h);

    ok(rc == ESP_OK, "a responder answering all 3 retries is found");
    ok(h.n == 1, "...and reported once, not three times");
}

int main(void)
{
    case_parse_correctness();
    case_retry_recovers_loss();
    case_dedup_holds();
    printf("ssdp wire: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
