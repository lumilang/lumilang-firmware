/*
 * The `ssdp` capability.
 *
 * SSDP is UDP, so requiring `tcp` looks wrong until you read the manifest as
 * what it is: a plugin depending on "the IP stack is up and I may open a
 * socket". `tcp` is the capability that owns that promise, and saying so is
 * what lets a set with no networking plugins be built without lwip at all.
 *
 * This has never run against a real Sonos. It compiles and builds a conformant
 * M-SEARCH, and it is exercised in the emulator against mock responders rather
 * than against silence.
 *
 * The destination is a build-time constant so the lab can move it. QEMU's
 * user-mode stack carries no multicast, so a search sent to the group is a send
 * that fails - but this client never joins the group either. It sends, and it
 * reads unicast replies on its own ephemeral port, which means the address is
 * doing nothing here but addressing. A set composed with CAP_SSDP_ADDR pointed
 * at SLIRP's host address runs every line below unchanged - but there is
 * nothing at that address any more. The mock it ran against, waveshare-ui's
 * tools/ssdpmock, was deleted with that tree on 2026-09-04, so nothing in this
 * repository answers an M-SEARCH and none of this is exercised anywhere.
 * LAB-11 is `next` and carries what restoring it costs. Unsolicited NOTIFY and
 * IGMP membership were never reachable that way and were never tested either.
 */
/* @req PLG-3 */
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
    if (sendto(fd, req, n, 0, (struct sockaddr *) &dst, sizeof(dst)) < 0) {
        ESP_LOGW(TAG, "M-SEARCH for %s could not be sent to %s — no route "
                      "(in the emulator, compose the set with SSDP_TARGET)",
                 st, SSDP_ADDR);
        close(fd);
        return ESP_ERR_INVALID_STATE;
    }

    char buf[768], location[192], usn[128];
    int64_t deadline = esp_timer_get_time() + (int64_t) timeout_ms * 1000;
    int hits = 0;
    while (esp_timer_get_time() < deadline) {
        int got = recv(fd, buf, sizeof(buf) - 1, 0);
        if (got <= 0) {
            continue;
        }
        buf[got] = '\0';
        if (!header(buf, "LOCATION", location, sizeof(location))) {
            continue;
        }
        if (!header(buf, "USN", usn, sizeof(usn))) {
            usn[0] = '\0';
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
