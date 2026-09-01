/* @req PLG-22
 *
 * The websocket capability's frames, and its one trust decision, asked on
 * a host in a millisecond.
 *
 * test_samsung_loop.sh proves the whole thing against the reference's mock
 * TV: a pairing pins the certificate, a reconnect with the same one is
 * silent, a swapped certificate is refused before the token goes out.
 * That proof needs an emulator, a TLS handshake and forty seconds. This
 * needs cc:
 *
 *     cc -Wall -Wextra -Werror -o test_ws_wire test_ws_wire.c \
 *        ../caps/cap_ws/ws_wire.c -I../caps/cap_ws
 *
 * What it proves: the frame layout is RFC 6455's client layout (FIN, mask
 * bit, the three length encodings, the mask and the masked payload); an
 * incoming header is read the same way; and ws_pin_decide - the whole of
 * the certificate policy, which cap_ws.c hands mbedTLS's verify callback
 * to - refuses a certificate that is not the pinned one, whatever else is
 * true of it, and accepts the pinned one whatever mbedTLS thinks of its
 * issuer. The last section is written so that loosening the policy - a
 * mismatch that returns 0, a pin that is consulted only sometimes - turns
 * a line here red.
 *
 * What it cannot prove: that cap_ws.c still installs the callback, and
 * that esp_tls still runs the handshake with verification required. Both
 * are three lines in cap_ws.c; the bench is where a change to them shows,
 * because a swapped certificate would stop being refused there. And the
 * fingerprint here is a 32-byte value the test made up: the hashing of
 * a real certificate is mbedTLS's, and the bench does it with two real
 * ones.
 */
#include <stdio.h>
#include <string.h>

#include "ws_wire.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* ---------------------------------------------------------- frames ------ */

static void frames(void)
{
    uint8_t out[70000];
    const uint32_t mask = 0x12345678u;

    /* A short text frame: 2-byte header, mask, masked payload. */
    size_t n = ws_frame_encode(0x1, "Hi", 2, mask, out, sizeof(out));
    ok(n == 8, "a 2-byte text message is an 8-byte frame");
    ok(out[0] == 0x81, "FIN set, opcode text: one frame per message");
    ok(out[1] == 0x82, "MASK bit set with the length in the low seven bits - "
                       "a server drops an unmasked client frame");
    ok(out[2] == 0x12 && out[3] == 0x34 && out[4] == 0x56 && out[5] == 0x78,
       "the mask follows the header, big-endian");
    ok(out[6] == ('H' ^ 0x12) && out[7] == ('i' ^ 0x34),
       "the payload is XORed with the mask, byte by byte");

    /* Unmasking is its own inverse. */
    uint8_t m[4] = { 0x12, 0x34, 0x56, 0x78 };
    ws_unmask(out + 6, 2, m);
    ok(out[6] == 'H' && out[7] == 'i', "unmasking the frame gives the message back");

    /* An empty message is a legal frame (a ping's payload, say). */
    n = ws_frame_encode(0x9, "", 0, mask, out, sizeof(out));
    ok(n == 6 && out[0] == 0x89 && out[1] == 0x80, "an empty ping is header and mask only");

    /* The length encodings, at their boundaries. */
    uint8_t payload[65535];
    memset(payload, 'x', sizeof(payload));
    n = ws_frame_encode(0x1, payload, 125, mask, out, sizeof(out));
    ok(n == 125 + 6 && out[1] == (0x80 | 125), "125 bytes still fits the 7-bit length");
    n = ws_frame_encode(0x1, payload, 126, mask, out, sizeof(out));
    ok(n == 126 + 8 && out[1] == (0x80 | 126) && out[2] == 0 && out[3] == 126,
       "126 bytes takes the 16-bit length");
    n = ws_frame_encode(0x1, payload, 65535, mask, out, sizeof(out));
    ok(n == 65535 + 8 && out[2] == 0xFF && out[3] == 0xFF, "65535 is the largest sent");
    ok(ws_frame_encode(0x1, payload, 65536, mask, out, sizeof(out)) == 0,
       "65536 is refused rather than sent with a 64-bit length nothing here "
       "needs");
    ok(ws_frame_encode(0x1, "Hi", 2, mask, out, 7) == 0,
       "a buffer one byte short is refused, not overrun");
    ok(ws_frame_encode(0x1, "Hi", 2, mask, out, 8) == 8,
       "a buffer exactly the size is enough");
    ok(ws_frame_encode(0x1, payload, 126, mask, out, 126 + 8) == 126 + 8,
       "the overhead covers the 16-bit length");

    /* The masked payload of a long frame lands where the header says. */
    n = ws_frame_encode(0x1, payload, 300, mask, out, sizeof(out));
    ok(n == 308 && out[8] == ('x' ^ 0x12) && out[307] == ('x' ^ m[299 & 3]),
       "a 300-byte message's payload starts after the 4-byte header and mask");

    /* Reading server frames: unmasked, the same three length encodings. */
    ws_head_t hd;
    uint8_t h1[2] = { 0x81, 0x05 };
    ws_head_parse(h1, &hd);
    ok(hd.fin && hd.opcode == 1 && !hd.masked && hd.len == 5 && hd.ext == 0,
       "a short server frame: FIN, text, unmasked, 5 bytes, no extension");
    uint8_t h2[2] = { 0x01, 0x7E };
    ws_head_parse(h2, &hd);
    ok(!hd.fin && hd.opcode == 1 && hd.ext == 2,
       "a continued frame with a 16-bit length still to read");
    uint8_t h3[2] = { 0x88, 0xFF };
    ws_head_parse(h3, &hd);
    ok(hd.fin && hd.opcode == 8 && hd.masked && hd.ext == 8,
       "a close frame with the 64-bit length (masked, as a client's would be)");

    size_t len = 0;
    uint8_t e2[2] = { 0x01, 0x2C };
    ok(ws_ext_len(e2, 2, &len) && len == 300, "a 16-bit length reads big-endian");
    uint8_t e8[8] = { 0, 0, 0, 0, 0, 1, 0, 0 };
    ok(ws_ext_len(e8, 8, &len) && len == 65536, "a 64-bit length within 32 bits reads");
    uint8_t huge[8] = { 0, 0, 0, 1, 0, 0, 0, 0 };
    ok(!ws_ext_len(huge, 8, &len),
       "a length needing the top four bytes is refused: a peer claiming a "
       "4 GB message is not one to keep reading from");
    ok(!ws_ext_len(e2, 3, &len), "an extension of a length that does not exist is refused");
}

/* ------------------------------------------------------------- pin ------ */

/* mbedTLS's own view of an appliance certificate: self-signed, so the
 * issuer is unknown and it is not trusted. Every TV looks like this. */
#define SELF_SIGNED (WS_PIN_NOT_TRUSTED | 0x0020u /* + BADCRL_EXPIRED, as a second bit to see kept */)

static void pin(void)
{
    static const uint8_t tv[32]    = { 0xa1, 0xa2, 0xa3, 0xa4 };
    static const uint8_t other[32] = { 0xb1, 0xb2, 0xb3, 0xb4 };
    ws_pin_state_t st;

    /* First use: no pin. The certificate is accepted this once and
     * recorded, for the caller to store when it has proof it reached the
     * right device. This is the trust-the-network-once moment, written
     * down here so a change to it is a diff. */
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(0, tv, NULL, SELF_SIGNED, &st) == 0,
       "first use: a self-signed leaf is accepted with no pin");
    ok(st.seen_valid && memcmp(st.seen, tv, 32) == 0 && !st.mismatch,
       "and its fingerprint is what the caller gets to keep");

    /* Pinned and matching: accepted whatever mbedTLS thought of the issuer
     * - that is the point of a pin. */
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(0, tv, tv, SELF_SIGNED, &st) == 0,
       "the pinned certificate is accepted, self-signed or not");
    ok(!st.mismatch && st.seen_valid, "and not marked as a mismatch");

    /* Pinned and different: refused. This is the line that must stay red
     * if anyone makes the mismatch return 0. */
    memset(&st, 0, sizeof(st));
    uint32_t f = ws_pin_decide(0, other, tv, SELF_SIGNED, &st);
    ok(f != 0, "a different certificate is refused");
    ok((f & WS_PIN_NOT_TRUSTED) != 0, "refused as not trusted, the flag the handshake fails on");
    ok((f & SELF_SIGNED) == SELF_SIGNED, "mbedTLS's own findings are kept, not overwritten");
    ok(st.mismatch, "and the caller can name the reason: the pin, not the network");
    ok(st.seen_valid && memcmp(st.seen, other, 32) == 0,
       "the certificate that was refused is still reported, so the screen "
       "can say it changed rather than that nothing answered");

    /* A different certificate that mbedTLS happened to like (a CA-signed
     * one, flags 0) is still refused: the pin is the identity, not the
     * issuer. Loosening to "pinned OR valid" turns this red. */
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(0, other, tv, 0, &st) == WS_PIN_NOT_TRUSTED && st.mismatch,
       "a certificate mbedTLS would have trusted is refused when it is not "
       "the pinned one");

    /* One bit different is different. */
    uint8_t nearly[32];
    memcpy(nearly, tv, 32);
    nearly[31] ^= 1;
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(0, nearly, tv, SELF_SIGNED, &st) != 0,
       "a fingerprint one bit off the pin is refused - the comparison is "
       "all 32 bytes");

    /* The chain above the leaf is ignored, in both directions: it cannot
     * make an unpinned leaf pass, and it does not consult the pin. */
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(1, other, tv, SELF_SIGNED, &st) == 0 && !st.seen_valid && !st.mismatch,
       "an intermediate is neither checked against the pin nor recorded");
    ok(ws_pin_decide(0, other, tv, SELF_SIGNED, &st) != 0,
       "and the leaf after it is still held to the pin");

    /* A leaf that could not be hashed cannot be pinned, so cannot pass. */
    memset(&st, 0, sizeof(st));
    ok(ws_pin_decide(0, NULL, NULL, SELF_SIGNED, &st) != 0 && !st.seen_valid,
       "a leaf that would not hash is refused even on first use - "
       "nothing unverifiable is trusted by accident");
    ok(ws_pin_decide(0, NULL, tv, 0, &st) != 0,
       "and refused with a pin, even if mbedTLS had no complaint");

    /* The constants are mbedTLS's; cap_ws.c static-asserts the same. */
    ok(WS_PIN_NOT_TRUSTED == 0x0008 && WS_PIN_OTHER == 0x0100,
       "the flags are the numbers mbedTLS fails a handshake on");
}

int main(void)
{
    frames();
    pin();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
