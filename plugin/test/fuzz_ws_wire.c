/*
 * libFuzzer harness for ws_wire.c - the websocket capability's frame layout
 * and pin decision, the same subject plugin/test/test_ws_wire.c exercises
 * with hand-written cases. This throws arbitrary bytes at it instead.
 *
 * @req PLG-22
 * @req SEC-2
 *
 * One byte of the fuzz input selects which side is exercised:
 *
 *   0  decode: ws_head_parse() -> ws_ext_len() -> ws_unmask(), in the same
 *      order cap_ws.c's recv_frame() reads them off the wire (2-byte
 *      header, then 0/2/8 bytes of extended length, then a 4-byte mask,
 *      then the payload) - the one path here that is genuinely bytes from
 *      a network peer.
 *   1  encode: ws_frame_encode() with a fuzzed opcode, mask and - crucially
 *      - a fuzzed, deliberately small output-buffer capacity, to walk the
 *      `cap < head + len` refusal boundary from both sides.
 *   2  pin: ws_pin_decide() with fuzzed depth/fingerprint/pin/flags. Fixed-
 *      size 32-byte buffers throughout, so there is no length arithmetic to
 *      break, but it is still the whole of the trust decision this file
 *      makes and costs nothing extra to include.
 *
 * Build and run:
 *
 *     python3 plugin/test/fuzz_ws_wire.py
 *     python3 plugin/test/fuzz_ws_wire.py --runs 3000000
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
    if (size < 1 + 32 + 32 + 4) return;
    int depth = (int) (int8_t) data[0];
    data += 1;
    const uint8_t *lumip_bytes = data;
    data += 32;
    const uint8_t *pin_bytes = data;
    data += 32;
    uint32_t flags = ((uint32_t) data[0] << 24) | ((uint32_t) data[1] << 16)
                    | ((uint32_t) data[2] << 8) | data[3];
    data += 4; size -= (1 + 32 + 32 + 4);

    /* fp/pin are NULL sometimes (the "could not hash" / "first use" cases
     * ws_pin_decide's own contract names), driven by a leftover byte when
     * there is one. */
    const uint8_t *fp = lumip_bytes;
    const uint8_t *pin = pin_bytes;
    if (size >= 1) {
        if (data[0] & 1) fp = NULL;
        if (data[0] & 2) pin = NULL;
    }

    ws_pin_state_t st;
    memset(&st, 0, sizeof st);
    ws_pin_decide(depth, fp, pin, flags, &st);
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
