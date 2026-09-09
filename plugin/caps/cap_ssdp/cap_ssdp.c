/*
 * The `ssdp` capability.
 *
 * SSDP is UDP, so requiring `tcp` looks wrong until you read the manifest as
 * what it is: a plugin depending on "the IP stack is up and I may open a
 * socket". `tcp` is the capability that owns that promise, and saying so is
 * what lets a set with no networking plugins be built without lwip at all.
 *
 * test_ssdp_wire.c (PLG-45) compiles this file unchanged and runs it against
 * a real UDP responder on loopback: a spec-shaped reply parses correctly, a
 * responder that drops all but the last of 3 retried M-SEARCHes is still
 * found, and one that answers all 3 is reported once, not three times. It
 * proves none of that against real hardware, an emulator, or a multicast
 * path - QEMU's user-mode stack still carries no multicast, and LAB-11
 * (`next`) is what restoring an emulator-level mock costs.
 *
 * The destination is a build-time constant so the lab and the test can move
 * it. Unsolicited NOTIFY and IGMP membership are never reachable this way
 * and are not tested either.
 */
/* @req PLG-3
 * @req PLG-45
 */
#include "cap_ssdp.h"

#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "cap_tcp.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "cap.ssdp";

/* The real group and port, unless a build says otherwise. Production images
 * take these; the emulator's sets are composed with SSDP_TARGET set. */
#ifndef CAP_SSDP_ADDR
#define CAP_SSDP_ADDR "239.255.255.250"
#endif
#ifndef CAP_SSDP_PORT
#define CAP_SSDP_PORT 1900
#endif

#define SSDP_ADDR CAP_SSDP_ADDR
#define SSDP_PORT CAP_SSDP_PORT

/* Retries, and how many distinct responders one search remembers. Both are
 * PLG-45: reference-implementations/sonos/README.md measured a real,
 * actively-playing Sonos zone answering only 9 of 12 solo M-SEARCHes and
 * found that raising the burst from 3 to 8 bought nothing further, and
 * reference-implementations/samsung-tv/samsung.py - the reference client
 * against a real Samsung TV - already sends 3 before it listens. A source
 * past the SSDP_MAX_SOURCESth distinct one a search hears from is not
 * deduped against - 32 stack-local entries (512 bytes) is well past any
 * home network's device count, so this bounds a search's own stack rather
 * than actually limiting anything a real network is expected to hit. */
#define SSDP_SEND_ATTEMPTS 3
#define SSDP_MAX_SOURCES 32

/* Case-insensitive header lookup. SSDP responders disagree about the case of
 * "LOCATION" in practice, and a case-sensitive match silently finds nothing —
 * which looks exactly like an empty network. */
static bool header(const char *msg, const char *name, char *out, size_t cap)
{
    size_t nlen = strlen(name);
    for (const char *p = msg; *p; ) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t) (eol - p) : strlen(p);
        if (len > nlen && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            size_t vlen = len - nlen - 1;
            while (vlen && (*v == ' ' || *v == '\t')) { v++; vlen--; }
            while (vlen && (v[vlen - 1] == '\r' || v[vlen - 1] == ' ')) vlen--;
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return true;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return false;
}

static bool same_source(const struct sockaddr_in *a, const struct sockaddr_in *b)
{
    return a->sin_addr.s_addr == b->sin_addr.s_addr
        && a->sin_port == b->sin_port;
}

/* Has this source already answered somewhere earlier in the same search? */
static bool already_seen(const struct sockaddr_in *seen, int nseen,
                          const struct sockaddr_in *from)
{
    for (int i = 0; i < nseen; i++) {
        if (same_source(&seen[i], from)) {
            return true;
        }
    }
    return false;
}

esp_err_t cap_ssdp_search(const char *st, int timeout_ms, cap_ssdp_hit_t cb,
                          void *user)
{
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        return up;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        ESP_LOGW(TAG, "no socket for M-SEARCH");
        return ESP_FAIL;
    }
    struct timeval tv = { .tv_sec = 0, .tv_usec = 200 * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    char req[256];
    int n = snprintf(req, sizeof(req),
                     "M-SEARCH * HTTP/1.1\r\n"
                     "HOST: " SSDP_ADDR ":%d\r\n"
                     "MAN: \"ssdp:discover\"\r\n"
                     "MX: 1\r\n"
                     "ST: %s\r\n\r\n",
                     SSDP_PORT, st);

    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_port = htons(SSDP_PORT),
        .sin_addr.s_addr = inet_addr(SSDP_ADDR),
    };

    /* SSDP is UDP with no delivery guarantee; one send is a coin flip on a
     * real network, not a hypothesis - see the PLG-45 register entry for the
     * measured loss rate and the reference client's own burst count. Only a
     * responder that answers none of the three is unreachable. */
    bool any_sent = false;
    for (int i = 0; i < SSDP_SEND_ATTEMPTS; i++) {
        if (sendto(fd, req, n, 0, (struct sockaddr *) &dst, sizeof(dst)) >= 0) {
            any_sent = true;
        }
    }
    if (!any_sent) {
        ESP_LOGW(TAG, "M-SEARCH for %s could not be sent to %s — no route "
                      "(in the emulator, compose the set with SSDP_TARGET)",
                 st, SSDP_ADDR);
        close(fd);
        return ESP_ERR_INVALID_STATE;
    }

    /* Retrying means the same responder can answer more than once; net-agent
     * (the one caller that does not dedupe itself, by design) would report
     * it that many times. Dedupe by source address across the whole search
     * instead, so a caller sees each responder once regardless of how many
     * of the three attempts it heard. */
    struct sockaddr_in seen[SSDP_MAX_SOURCES];
    int nseen = 0;

    char buf[768], location[192], usn[128];
    int64_t deadline = esp_timer_get_time() + (int64_t) timeout_ms * 1000;
    int hits = 0;
    while (esp_timer_get_time() < deadline) {
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        int got = recvfrom(fd, buf, sizeof(buf) - 1, 0,
                            (struct sockaddr *) &from, &fromlen);
        if (got <= 0) {
            continue;
        }
        if (already_seen(seen, nseen, &from)) {
            continue;
        }
        buf[got] = '\0';
        if (!header(buf, "LOCATION", location, sizeof(location))) {
            continue;
        }
        if (!header(buf, "USN", usn, sizeof(usn))) {
            usn[0] = '\0';
        }
        if (nseen < SSDP_MAX_SOURCES) {
            seen[nseen++] = from;
        }
        hits++;
        if (cb && !cb(location, usn, user)) {
            break;
        }
    }
    close(fd);
    /* Protocol, not diagnostics. Anything the host parses goes through
     * printf: the log level is a knob an operator turns, and a marker
     * that disappears when someone turns it down is a marker the harness
     * cannot rely on. */
    printf("@@SSDP %s via %s: %d responder(s)\n", st, SSDP_ADDR, hits);
    return hits ? ESP_OK : ESP_ERR_NOT_FOUND;
}
