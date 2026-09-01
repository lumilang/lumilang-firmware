/* @req PLG-19
 *
 * The magic packet, held up to the light.
 *
 * Wake-on-LAN has no acknowledgement and, on this bench, no broadcast
 * domain: SLIRP is NAT with nothing behind it, so the broadcast copy goes
 * nowhere and test_samsung_loop.sh can only see the unicast copy arrive
 * at a listener. Whether the *bytes* are the ones a NIC wakes on is a
 * different question, and one that fits a host:
 *
 *     cc -Wall -Wextra -Werror -o test_wol_frame test_wol_frame.c \
 *        ../caps/cap_wol/wol_frame.c -I../caps/cap_wol
 *
 * What this proves: the datagram's payload is six bytes of 0xFF followed
 * by the target MAC sixteen times, 102 bytes, nothing before, nothing
 * after, for any MAC including the awkward ones. That is the whole of the
 * standard, and it is what every NIC's data sheet says it scans for.
 *
 * What this cannot prove, and nothing short of a TV can: that the frame
 * leaves the panel's interface as a broadcast rather than being dropped
 * by an access point that filters them; that the TV's NIC is listening in
 * standby (a setting on the set, off on some); that the MAC the plugin
 * learned from /api/v2/ is the interface the TV sleeps on (wifiMac is,
 * for a TV on WiFi; a set on Ethernet reports the wired one elsewhere);
 * or that the switch between them forwards it. Those are on the
 * first-contact list in samsung_tv.c.
 */
#include <stdio.h>
#include <string.h>

#include "wol_frame.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void frame_for(const uint8_t mac[6], const char *label)
{
    uint8_t out[WOL_FRAME_LEN + 4];
    memset(out, 0x5A, sizeof(out));   /* a guard past the end */
    size_t n = wol_frame(mac, out);
    char what[128];

    snprintf(what, sizeof(what), "%s: 102 bytes", label);
    ok(n == 102 && WOL_FRAME_LEN == 102, what);

    snprintf(what, sizeof(what), "%s: six bytes of 0xFF first", label);
    int sync = 1;
    for (int i = 0; i < 6; i++) {
        sync &= out[i] == 0xFF;
    }
    ok(sync, what);

    snprintf(what, sizeof(what), "%s: then the MAC sixteen times, in order", label);
    int reps = 1;
    for (int r = 0; r < 16; r++) {
        reps &= memcmp(out + 6 + r * 6, mac, 6) == 0;
    }
    ok(reps, what);

    snprintf(what, sizeof(what), "%s: nothing written past the packet", label);
    ok(out[102] == 0x5A && out[103] == 0x5A && out[104] == 0x5A && out[105] == 0x5A, what);
}

int main(void)
{
    /* The mock TV's MAC, the one the bench sees in @@WOL. */
    static const uint8_t samsung[6] = { 0x04, 0xB9, 0xE3, 0x00, 0x00, 0x01 };
    frame_for(samsung, "the mock TV");

    /* A MAC that is itself 0xFF in places must not be mistaken for the
     * sync stream, and one of zeros must not be dropped as empty. */
    static const uint8_t ffs[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    frame_for(ffs, "all-ones");
    static const uint8_t zeros[6] = { 0, 0, 0, 0, 0, 0 };
    frame_for(zeros, "all-zeros");
    static const uint8_t mixed[6] = { 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00 };
    frame_for(mixed, "alternating");

    /* Two different MACs give two different packets: the seventeenth
     * repetition is not silently the first one's. */
    uint8_t a[WOL_FRAME_LEN], b[WOL_FRAME_LEN];
    static const uint8_t other[6] = { 0x04, 0xB9, 0xE3, 0x00, 0x00, 0x02 };
    wol_frame(samsung, a);
    wol_frame(other, b);
    ok(memcmp(a, b, WOL_FRAME_LEN) != 0 && memcmp(a, b, 6) == 0,
       "two MACs differ only after the sync stream");
    ok(a[101] == 0x01 && b[101] == 0x02,
       "the last byte of the packet is the last byte of the MAC - the "
       "sixteenth copy is complete");

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
