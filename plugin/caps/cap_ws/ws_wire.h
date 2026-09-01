#pragma once
/*
 * The websocket capability's decisions about bytes, and about trust.
 *
 * Internal to cap_ws: the capability's surface is the four functions in
 * include/cap_ws.h. This is the half of it with no socket and no mbedTLS
 * in it - how a client frame is laid out, how a server frame's header is
 * read, and what happens to a handshake when the certificate is or is not
 * the pinned one - so plugin/test/test_ws_wire.c can compile it with cc
 * and ask the questions the bench can only ask with a whole TV: the pin
 * check in particular, which is the one decision in this capability that
 * must not loosen without a test going red.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------- frames ------ */

/* Client frames are masked (RFC 6455 5.3), one frame per message, and
 * nothing this serves sends a message over 65535 bytes. Lay `payload` out
 * as a frame in `out`; len + WS_FRAME_OVERHEAD always suffices. `mask` is
 * the caller's random word; the wire needs it unpredictable, the layout
 * does not care. Returns the frame length, or 0 when the payload is too
 * long or the buffer too small. */
#define WS_FRAME_OVERHEAD 8
size_t ws_frame_encode(uint8_t opcode, const void *payload, size_t len,
                       uint32_t mask, uint8_t *out, size_t cap);

/* The first two bytes of an incoming frame, read. `ext` is how many more
 * bytes of length follow (0, 2 or 8); `len` is the payload length when
 * ext is 0. */
typedef struct {
    bool    fin;
    uint8_t opcode;
    bool    masked;
    size_t  len;
    size_t  ext;
} ws_head_t;
void ws_head_parse(const uint8_t h[2], ws_head_t *out);

/* The extended length, from the `ext` bytes that followed. Returns false
 * for a 64-bit length that needs its top four bytes: nothing on this
 * device can hold that and a peer that claims it is not one to keep
 * reading from. */
bool ws_ext_len(const uint8_t *ext, size_t n, size_t *len);

/* XOR `n` bytes with the 4-byte mask, in place. Its own inverse. */
void ws_unmask(uint8_t *buf, size_t n, const uint8_t mask[4]);

/* ------------------------------------------------------------- pin ------ */

/* Verification flags as mbedTLS defines them; cap_ws.c static-asserts the
 * equality so this file can say "not trusted" without including mbedTLS. */
#define WS_PIN_NOT_TRUSTED 0x0008u   /* MBEDTLS_X509_BADCERT_NOT_TRUSTED */
#define WS_PIN_OTHER       0x0100u   /* MBEDTLS_X509_BADCERT_OTHER */

typedef struct {
    uint8_t seen[32];    /* the leaf's fingerprint, once seen */
    bool    seen_valid;
    bool    mismatch;    /* a pin was set and the leaf was not it */
} ws_pin_state_t;

/* The verify callback's decision, for one certificate of the peer's
 * chain. `depth` is 0 for the leaf; `fp` is its SHA-256, or NULL when
 * hashing failed; `pin` is the fingerprint the caller insists on, or NULL
 * on first use; `flags` are what mbedTLS found wrong with the certificate
 * before asking (self-signed, unknown issuer - always something, for an
 * appliance). Returns the flags the handshake proceeds with: 0 to accept,
 * anything else to fail before a byte of HTTP is sent.
 *
 * The policy, in full, so a change to it is a diff here and a red test:
 *   - certificates above the leaf are neither trusted nor needed: 0;
 *   - a leaf that cannot be hashed cannot be pinned: refused;
 *   - a pin that does not match: refused, with mbedTLS's own flags kept
 *     and NOT_TRUSTED added, and `mismatch` set so the caller can name
 *     the reason;
 *   - a pin that matches, or no pin (first use): accepted, whatever
 *     mbedTLS thought of the issuer, and the fingerprint recorded in
 *     `seen` for the caller to store once it has proof it reached the
 *     right device. */
uint32_t ws_pin_decide(int depth, const uint8_t *fp, const uint8_t *pin,
                       uint32_t flags, ws_pin_state_t *st);
