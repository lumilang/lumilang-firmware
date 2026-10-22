/* @req PLG-45
 * cap_ssdp_search(), unchanged, against a forked UDP responder on loopback:
 * a real reply parses, a responder heard only on the 3rd retry is found, and
 * one answering every retry is reported once. Build: plugin/test/host_tests.sh.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <unistd.h>

#include "cap_ssdp.h"
#include "esp_log.h"
#include "esp_timer.h"

/* cap_ssdp.c's two links into host_shim.c, without its FreeRTOS emulation. */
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

#define STOP_DATAGRAM "stop"

/* Until STOP_DATAGRAM or 5 s idle; the third-only mode is the Sonos loss PLG-45 measured. */
static void responder(int responder_socket, responder_mode_t mode)
{
    struct timeval idle = { .tv_sec = 5 };
    setsockopt(responder_socket, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle));
    int received = 0;
    for (;;) {
        char datagram[512];
        struct sockaddr_in from;
        socklen_t from_length = sizeof(from);
        int length = recvfrom(responder_socket, datagram, sizeof(datagram), 0,
                              (struct sockaddr *) &from, &from_length);
        if (length < 0) {
            break;
        }
        if (length == (int) strlen(STOP_DATAGRAM)
            && memcmp(datagram, STOP_DATAGRAM, length) == 0) {
            break;
        }
        received++;
        if (mode == REPLY_THIRD_DATAGRAM_ONLY && received < 3) {
            continue;
        }
        sendto(responder_socket, REAL_REPLY, strlen(REAL_REPLY), 0,
               (struct sockaddr *) &from, from_length);
    }
    close(responder_socket);
    _exit(0);
}

static struct sockaddr_in responder_address(void)
{
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(CAP_SSDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    return address;
}

/* Bound before fork: the three back-to-back M-SEARCHes can land before a child binds. */
static pid_t spawn_responder(responder_mode_t mode)
{
    int responder_socket = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in address = responder_address();
    if (responder_socket < 0
        || bind(responder_socket, (struct sockaddr *) &address,
                sizeof(address)) < 0) {
        perror("  FAIL  binding the responder to CAP_SSDP_PORT");
        exit(1);
    }
    pid_t pid = fork();
    if (pid == 0) {
        responder(responder_socket, mode);
    }
    close(responder_socket);
    return pid;
}

static void stop_responder(pid_t pid)
{
    int sender = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in address = responder_address();
    sendto(sender, STOP_DATAGRAM, strlen(STOP_DATAGRAM), 0,
           (struct sockaddr *) &address, sizeof(address));
    close(sender);
    int status;
    waitpid(pid, &status, 0);
}

typedef struct {
    int  count;
    char location[192];
    char usn[128];
} hits_t;

static bool record_hit(const char *location, const char *usn, void *user)
{
    hits_t *hits = user;
    hits->count++;
    snprintf(hits->location, sizeof(hits->location), "%s", location);
    snprintf(hits->usn, sizeof(hits->usn), "%s", usn ? usn : "");
    return true;
}

static esp_err_t run_search(responder_mode_t mode, hits_t *hits)
{
    pid_t pid = spawn_responder(mode);
    esp_err_t result = cap_ssdp_search("ssdp:all", 500, record_hit, hits);
    stop_responder(pid);
    return result;
}

static void case_parse_correctness(void)
{
    hits_t hits = {0};
    esp_err_t result = run_search(REPLY_EVERY_DATAGRAM, &hits);

    ok(result == ESP_OK, "a real, spec-shaped reply is found");
    ok(strcmp(hits.location,
              "http://127.0.0.1:1400/xml/device_description.xml") == 0,
       "LOCATION is parsed correctly");
    ok(strcmp(hits.usn,
              "uuid:RINCON_TEST::urn:schemas-upnp-org:device:ZonePlayer:1")
       == 0, "USN is parsed correctly");
}

static void case_retry_recovers_loss(void)
{
    hits_t hits = {0};
    esp_err_t result = run_search(REPLY_THIRD_DATAGRAM_ONLY, &hits);

    ok(result == ESP_OK,
       "a responder answering only the 3rd retried M-SEARCH is still found");
    ok(hits.count == 1, "...and reported exactly once");
}

static void case_dedup_holds(void)
{
    hits_t hits = {0};
    esp_err_t result = run_search(REPLY_EVERY_DATAGRAM, &hits);

    ok(result == ESP_OK, "a responder answering all 3 retries is found");
    ok(hits.count == 1, "...and reported once, not three times");
}

int main(void)
{
    case_parse_correctness();
    case_retry_recovers_loss();
    case_dedup_holds();
    printf("ssdp wire: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
