#pragma once
/*
 * cap_ws's frame layout and trust decision, with no socket and no mbedTLS, so
 * plugin/test/test_ws_wire.c can check them with cc. Internal to cap_ws.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "include/cap_ws.h"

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

/* ----------------------------------------------------------- trust ------ */

/* Verification flags as mbedTLS defines them; cap_ws.c static-asserts the
 * equality so this file can say "not trusted" without including mbedTLS. */
#define WS_PIN_NOT_TRUSTED 0x0008u   /* MBEDTLS_X509_BADCERT_NOT_TRUSTED */
#define WS_PIN_OTHER       0x0100u   /* MBEDTLS_X509_BADCERT_OTHER */

typedef struct {
    bool bundle;     /* esp_crt_bundle_attach, else ws_pin_decide's verifier */
    bool skip_cn;
} ws_tls_setup_t;
/* False refuses before connecting: not a TLS mode, or pinned with no pin. */
bool ws_tls_setup(cap_ws_mode_t mode, const uint8_t *pin, ws_tls_setup_t *out);

typedef struct {
    uint8_t seen[32];    /* the leaf's fingerprint, once seen */
    bool    seen_valid;
    bool    mismatch;    /* pinned, and the leaf was not the pin */
} ws_pin_state_t;

/* Flags to proceed with (0 accepts); modes but PINNED/TOFU get `flags` back. */
uint32_t ws_pin_decide(cap_ws_mode_t mode, int depth, const uint8_t *fp,
                       const uint8_t *pin, uint32_t flags, ws_pin_state_t *st);
