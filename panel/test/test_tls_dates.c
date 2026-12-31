/* @req SEC-65
 *
 * A certificate's dates against the panel's clock, with ESP-IDF's mbedTLS built as the image builds it, a real handshake over
 * loopback with a server that holds one of three certificates (panel/test/test_tls_dates.py makes them and starts it), and the
 * file panel/main/tls_dates.c linked as the image links it (mbedTLS's chain verification wrapped). The clock is the one thing here that is
 * not the panel's: panel_time_now() answers what each case says.
 *
 *     test_tls_dates VALID_PORT EXPIRED_PORT FUTURE_PORT FOREIGN_PORT NOW STALE AHEAD   (the clocks in seconds since 1970)
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "panel_time.h"
#ifndef BEFORE
#include "tls_dates.h"
#endif
#include "real_tls.h"

esp_log_level_t host_log_level = ESP_LOG_WARN;   /* the shim's log, which tls_dates.c writes to */

static bool s_known;
static bool s_answered;   /* the time came from NTP or the server, not only from a clock chip */
static time_t s_clock;

/* mbedTLS reads time(), which on the panel is the wall clock the same SNTP answer sets: here it is the case's clock, and the seconds
 * since boot of a panel nobody has set when the clock is not known. */
time_t time(time_t *out)
{
    time_t now = s_known ? s_clock : 7;
    if (out) *out = now;
    return now;
}

bool panel_time_now(time_t *out)
{
    if (!s_known) return false;
    if (out) *out = s_clock;
    return true;
}

int64_t esp_timer_get_time(void)   /* the microseconds since boot tls_dates.c stamps a refusal with */
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t) now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

bool panel_time_answered(void)
{
    return s_known && s_answered;
}

panel_time_source_t panel_time_source(void)
{
    return PANEL_TIME_FROM_NTP;
}

static int s_asked_again;   /* how many times a refusal by the dates asked for the time again */

bool panel_time_ask_again(void)
{
    s_asked_again++;
    return true;
}

panel_time_state_t panel_time_state(void)
{
    return s_known && s_answered ? PANEL_TIME_SYNCED : PANEL_TIME_UNASKED;
}

/* 1: the handshake was done, so the certificate was taken; 0: it was refused, `why` says by what. */
/* A connection that sets its own authorities and no hook, as mqtt-link does for the fleet's broker. */
static esp_err_t own_chain(void *config)
{
    static mbedtls_x509_crt authorities;
    if (!authorities.raw.p) {
        mbedtls_x509_crt_init(&authorities);
        if (mbedtls_x509_crt_parse_file(&authorities, getenv("PANEL_AUTHORITIES")) < 0) return ESP_FAIL;
    }
    mbedtls_ssl_conf_ca_chain(config, &authorities, NULL);
    return ESP_OK;
}

static esp_err_t (*s_attach)(void *) = esp_crt_bundle_attach;

static int connect_to(int port, char *why, size_t why_size)
{
    int socket_id = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons((uint16_t) port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    snprintf(why, why_size, "no connection");
    if (connect(socket_id, (struct sockaddr *) &address, sizeof address) || fcntl(socket_id, F_SETFL, O_NONBLOCK)) {
        close(socket_id);
        return -1;
    }
    real_tls_t *tls = real_tls_open(socket_id, "localhost", s_attach);
    int result = 0;
    if (!tls) snprintf(why, why_size, "the client did not open");
    for (int tries = 0; tls && tries < 200; tries++) {
        result = real_tls_step(tls);
        if (result) break;
        struct pollfd wait = { .fd = socket_id, .events = POLLIN };
        poll(&wait, 1, 50);
    }
    if (tls && !result) snprintf(why, why_size, "the handshake did not end");
    if (result < 0) snprintf(why, why_size, "mbedTLS error -0x%04x", (unsigned) -result);   /* 0x2700: the certificate failed verification */
    real_tls_close(tls);
    close(socket_id);
    return result == 1;
}

static int fails, checks;

static void expect(const char *what, int port, bool known, time_t clock_seconds, bool accepted)
{
    char why[160];
    s_known = known;
    s_answered = known;
    s_clock = clock_seconds;
    int got = connect_to(port, why, sizeof why);
    checks++;
    if (got < 0 || got != accepted) {
        fails++;
        printf("  FAIL  %s: %s (%s)\n", what, got == 1 ? "taken" : "refused", got == 1 ? "" : why);
    } else {
        printf("  ok    %s: %s%s%s\n", what, accepted ? "taken" : "refused", accepted ? "" : " - ", accepted ? "" : why);
    }
}

int main(int argc, char **argv)
{
    if (argc != 8) {
        fprintf(stderr, "usage: test_tls_dates VALID EXPIRED FUTURE FOREIGN NOW STALE AHEAD\n");
        return 2;
    }
    int valid = atoi(argv[1]), expired = atoi(argv[2]), future = atoi(argv[3]), foreign = atoi(argv[4]);
    time_t now = atol(argv[5]), stale = atol(argv[6]), ahead = atol(argv[7]);

    expect("a certificate inside its dates, the clock known", valid, true, now, true);
    expect("an expired certificate, the clock known", expired, true, now, false);
    expect("a certificate not yet valid, the clock known", future, true, now, false);
    expect("an expired certificate, no clock yet", expired, false, 0, true);
    expect("a certificate not yet valid, no clock yet", future, false, 0, true);
    expect("an expired certificate, a clock from before the floor", expired, true, stale, true);
    expect("a certificate inside its dates, a clock years ahead", valid, true, ahead, false);
    expect("the same certificate once the clock is right again", valid, true, now, true);
    /* A refusal by the dates asks for the time again, at once; no other verdict does (the rate limit is panel_time.c's). */
    int before = s_asked_again;
    expect("an expired certificate, the clock known (asks again)", expired, true, now, false);
    checks++;
    if (s_asked_again != before + 1) { fails++; printf("  FAIL  a refusal by the dates asks the time again (%d -> %d)\n", before, s_asked_again); }
    else printf("  ok    a refusal by the dates asks the time again\n");
    before = s_asked_again;
#ifndef BEFORE
    tls_dates_last_flags();
    expect("a certificate no authority vouches for, also expired, the clock known", foreign, true, now, false);
    checks++;
    if (s_asked_again != before || tls_dates_last_flags() != 0) { fails++; printf("  FAIL  that certificate is reported as one the dates refused, and asks the time again\n"); }
    else printf("  ok    and it is not reported as expired, and asks nothing\n");
#endif
    expect("a certificate inside its dates (asks nothing)", valid, true, now, true);
    expect("an expired certificate, no clock yet (asks nothing)", expired, false, 0, true);
    checks++;
    if (s_asked_again != before) { fails++; printf("  FAIL  no refusal by the dates, no new question (%d -> %d)\n", before, s_asked_again); }
    else printf("  ok    taken certificates and an unknown clock ask nothing\n");
    s_attach = own_chain;
    /* A time only a clock chip held (not answered), after the floor, before the certificate began: the certificate is taken. */
    s_attach = esp_crt_bundle_attach;
    s_known = true;
    s_answered = false;
    s_clock = now;
    {
        char why[160];
        int got = connect_to(future, why, sizeof why);
        checks++;
        if (got != 1) { fails++; printf("  FAIL  a time only the clock chip held: a certificate not yet valid is refused (%s)\n", why); }
        else printf("  ok    a time only the clock chip held: a certificate not yet valid is taken\n");
    }
    s_attach = own_chain;
    expect("own authorities, no hook: an expired certificate, no clock yet", expired, false, 0, true);
    expect("own authorities, no hook: a certificate not yet valid, no clock yet", future, false, 0, true);
    expect("own authorities, no hook: an expired certificate, the clock known", expired, true, now, false);
#ifndef BEFORE
    expect("own authorities, no hook: a certificate of another authority, right after it", foreign, true, now, false);
    checks++;
    if (tls_dates_last_flags() != 0) { fails++; printf("  FAIL  the expired one's date is reported for the next refusal\n"); }
    else printf("  ok    and the expired one's date is not reported for it\n");
#endif
    expect("own authorities, no hook: a certificate inside its dates, the clock known", valid, true, now, true);
#ifndef BEFORE
    s_attach = tls_dates_undated;
    expect("a firmware transfer: an expired certificate, the clock known", expired, true, now, true);
    expect("a firmware transfer: a certificate not yet valid, the clock known", future, true, now, true);
    expect("a firmware transfer: an expired certificate, no clock", expired, false, 0, true);
#endif
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
