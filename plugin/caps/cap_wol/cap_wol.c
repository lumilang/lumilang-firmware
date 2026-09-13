/*
 * The `wol` capability.
 *
 * The packet is fixed by the NIC vendors, not by anyone here: six bytes of
 * 0xFF, then the target MAC sixteen times, 102 bytes in a UDP datagram. Port 9
 * (discard) is the convention; the NIC never looks at the port, only at the
 * payload, so the choice only matters for what a listener on the test bench
 * binds to.
 *
 * Two copies leave. The broadcast is the one that works on a real segment,
 * where the sleeping device has no address and nothing but its MAC. The
 * unicast copy to the last known address is the one the emulator can see:
 * SLIRP is NAT with no broadcast domain behind it, so the broadcast goes
 * nowhere there and the test asserts on the unicast copy instead. On real
 * hardware the unicast copy is at worst harmless and at best the one that
 * survives an access point that drops broadcasts.
 *
 * Each copy is sent WOL_REPEATS times, back to back. There is no
 * acknowledgement to a magic packet, so the only defence against a single
 * dropped datagram - routine on Wi-Fi, and routine for a broadcast most of
 * all - is sending it again; every mature sender (wakeonlan, etherwake, a
 * router or NAS's own WoL button) fires a short burst rather than one
 * packet.
 *
 * Requiring `tcp` for a UDP send reads the same way cap_ssdp explains it: the
 * dependency is on "the IP stack is up", and `tcp` is the capability that
 * owns that promise.
 */
/* @req PLG-19 */
#include "cap_wol.h"
#include "wol_frame.h"

#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "cap_tcp.h"
#include "esp_log.h"

static const char *TAG = "cap.wol";

#define WOL_PORT 9

/* Fire-and-forget UDP with no ack: three back-to-back sends per
 * destination, the same count wakeonlan and etherwake use, and cheap
 * enough that no delay between them is needed. */
#define WOL_REPEATS 3

/* Send `pkt` to `ip` WOL_REPEATS times back to back, one sockaddr built
 * once rather than reparsed per attempt. Returns how many of them left. */
static int send_repeated(int fd, const uint8_t *pkt, size_t n, const char *ip)
{
    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_port = htons(WOL_PORT),
        .sin_addr.s_addr = inet_addr(ip),
    };
    if (dst.sin_addr.s_addr == INADDR_NONE) {
        return 0;
    }
    int ok = 0;
    for (int i = 0; i < WOL_REPEATS; i++) {
        if (sendto(fd, pkt, n, 0, (struct sockaddr *) &dst, sizeof(dst)) >= 0) {
            ok++;
        }
    }
    return ok;
}

esp_err_t cap_wol_wake(const uint8_t mac[6], const char *last_ip)
{
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        return up;
    }

    uint8_t pkt[WOL_FRAME_LEN];
    size_t n = wol_frame(mac, pkt);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        ESP_LOGW(TAG, "no socket for the magic packet");
        return ESP_FAIL;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

    int bcast_sent = send_repeated(fd, pkt, n, "255.255.255.255");
    if (!bcast_sent) {
        ESP_LOGW(TAG, "broadcast copy could not be sent (no broadcast "
                      "domain on this link - expected in the emulator)");
    }
    int sent = bcast_sent;
    if (last_ip) {
        sent += send_repeated(fd, pkt, n, last_ip);
    }
    close(fd);

    /* Protocol, not diagnostics: the bench greps this to know a wake was
     * attempted, so it is printf rather than a log line an operator can
     * silence. */
    printf("@@WOL %02x:%02x:%02x:%02x:%02x:%02x %d copies\n",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], sent);
    return sent ? ESP_OK : ESP_FAIL;
}
