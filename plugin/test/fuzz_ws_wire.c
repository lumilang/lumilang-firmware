/*
 * libFuzzer harness for ws_wire.c (python3 plugin/test/fuzz_ws_wire.py).
 *
 * @req PLG-22
 * @req SEC-2
 *
 * The first byte selects: 0 decode a server frame the way recv_frame() reads
 * it; 1 encode with a fuzzed, often too small, output capacity; 2 the trust
 * decision with a fuzzed mode, trapping if a mode other than PINNED/TOFU
 * changes mbedTLS's flags.
 */
#include <stdint.h>
#include <string.h>

#include "ws_wire.h"

static void fuzz_decode(const uint8_t *data, size_t size)
{
    if (size < 2) return;
    uint8_t h[2] = { data[0], data[1] };
    data += 2; size -= 2;

    ws_head_t hd;
    ws_head_parse(h, &hd);

    size_t plen = hd.len;
    if (hd.ext) {
        if (size < hd.ext) return;
        size_t got;
        bool ok = ws_ext_len(data, hd.ext, &got);
        data += hd.ext; size -= hd.ext;
        if (!ok) return;
        plen = got;
    }

    uint8_t mask[4] = { 0, 0, 0, 0 };
    if (hd.masked) {
        if (size < 4) return;
        memcpy(mask, data, 4);
        data += 4; size -= 4;
    }

    /* Mirrors cap_ws.c's recv_frame(): a fixed-size buffer, and the
     * `keep = plen < len - 1 ? plen : len - 1` clamp against it. */
    static uint8_t buf[4096];
    size_t cap = sizeof buf - 1;
    size_t keep = plen < cap ? plen : cap;
    if (keep > size) keep = size;
    memcpy(buf, data, keep);
    if (hd.masked) ws_unmask(buf, keep, mask);
}

static void fuzz_encode(const uint8_t *data, size_t size)
{
    if (size < 6) return;
    uint8_t opcode = data[0];
    uint32_t mask = ((uint32_t) data[1] << 24) | ((uint32_t) data[2] << 16)
                  | ((uint32_t) data[3] << 8) | data[4];
    uint8_t cap_byte = data[5];
    data += 6; size -= 6;

    static uint8_t out[256 + WS_FRAME_OVERHEAD];
    size_t cap = cap_byte;
    if (cap > sizeof out) cap = sizeof out;
    ws_frame_encode(opcode, data, size, mask, out, cap);
}

static void fuzz_pin(const uint8_t *data, size_t size)
{
    if (size < 2 + 32 + 32 + 4) return;
    cap_ws_mode_t mode = (cap_ws_mode_t) (data[0] % 5);
    int depth = (int) (int8_t) data[1];
    data += 2;
    const uint8_t *lumip_bytes = data;
    data += 32;
    const uint8_t *pin_bytes = data;
    data += 32;
    uint32_t flags = ((uint32_t) data[0] << 24) | ((uint32_t) data[1] << 16)
                    | ((uint32_t) data[2] << 8) | data[3];
    data += 4; size -= (2 + 32 + 32 + 4);

    /* fp/pin are NULL sometimes (the "could not hash" / "first use" cases
     * ws_pin_decide's own contract names), driven by a leftover byte when
     * there is one. */
    const uint8_t *fp = lumip_bytes;
    const uint8_t *pin = pin_bytes;
    if (size >= 1) {
        if (data[0] & 1) fp = NULL;
        if (data[0] & 2) pin = NULL;
    }

    ws_tls_setup_t su;
    ws_tls_setup(mode, pin, &su);
    ws_pin_state_t st;
    memset(&st, 0, sizeof st);
    uint32_t out = ws_pin_decide(mode, depth, fp, pin, flags, &st);
    if (mode != CAP_WS_TLS_PINNED && mode != CAP_WS_TLS_TOFU && out != flags) {
        __builtin_trap();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    unsigned sel = data[0] % 3;
    data++; size--;

    switch (sel) {
    case 0: fuzz_decode(data, size); break;
    case 1: fuzz_encode(data, size); break;
    case 2: fuzz_pin(data, size); break;
    }
    return 0;
}
