/*
 * Frames and the trust decision, without a socket. See ws_wire.h for why this is a
 * file of its own; plugin/test/test_ws_wire.c is the reason.
 */
/* @req PLG-22 */
#include "ws_wire.h"

#include <string.h>

size_t ws_frame_encode(uint8_t opcode, const void *payload, size_t len,
                       uint32_t mask, uint8_t *out, size_t cap)
{
    size_t head = len < 126 ? 6 : 8;    /* 2 or 4 of header, 4 of mask */
    if (len > 65535 || cap < head + len) {
        return 0;
    }
    size_t i = 0;
    out[i++] = 0x80 | (opcode & 0x0f);          /* FIN, one frame per message */
    if (len < 126) {
        out[i++] = 0x80 | (uint8_t) len;        /* MASK bit: client frames are masked */
    } else {
        out[i++] = 0x80 | 126;
        out[i++] = (uint8_t) (len >> 8);
        out[i++] = (uint8_t) len;
    }
    uint8_t m[4] = { mask >> 24, mask >> 16, mask >> 8, mask };
    memcpy(out + i, m, 4);
    i += 4;
    memcpy(out + i, payload, len);
    ws_unmask(out + i, len, m);
    return i + len;
}

void ws_head_parse(const uint8_t h[2], ws_head_t *out)
{
    out->fin = (h[0] & 0x80) != 0;
    out->opcode = h[0] & 0x0f;
    out->masked = (h[1] & 0x80) != 0;
    size_t l = h[1] & 0x7f;
    out->len = l < 126 ? l : 0;
    out->ext = l == 126 ? 2 : l == 127 ? 8 : 0;
}

bool ws_ext_len(const uint8_t *ext, size_t n, size_t *len)
{
    if (n == 2) {
        *len = ((size_t) ext[0] << 8) | ext[1];
        return true;
    }
    if (n == 8) {
        /* Anything needing the top four bytes is not for this device. */
        if (ext[0] | ext[1] | ext[2] | ext[3]) {
            return false;
        }
        *len = ((size_t) ext[4] << 24) | ((size_t) ext[5] << 16) |
               ((size_t) ext[6] << 8) | ext[7];
        return true;
    }
    return false;
}

void ws_unmask(uint8_t *buf, size_t n, const uint8_t mask[4])
{
    for (size_t k = 0; k < n; k++) {
        buf[k] ^= mask[k & 3];
    }
}

bool ws_tls_setup(cap_ws_mode_t mode, const uint8_t *pin, ws_tls_setup_t *out)
{
    switch (mode) {
    case CAP_WS_TLS:
        *out = (ws_tls_setup_t) { .bundle = true, .skip_cn = false };
        return true;
    case CAP_WS_TLS_PINNED:
        *out = (ws_tls_setup_t) { .bundle = false, .skip_cn = true };
        return pin != NULL;
    case CAP_WS_TLS_TOFU:
        *out = (ws_tls_setup_t) { .bundle = false, .skip_cn = false };
        return true;
    default:
        return false;
    }
}

uint32_t ws_pin_decide(cap_ws_mode_t mode, int depth, const uint8_t *fp,
                       const uint8_t *pin, uint32_t flags, ws_pin_state_t *st)
{
    if (mode != CAP_WS_TLS_PINNED && mode != CAP_WS_TLS_TOFU) {
        return flags;
    }
    if (depth != 0) {
        return 0;
    }
    if (!fp) {
        return flags | WS_PIN_OTHER;
    }
    memcpy(st->seen, fp, 32);
    st->seen_valid = true;
    if (mode == CAP_WS_TLS_PINNED && (!pin || memcmp(fp, pin, 32) != 0)) {
        st->mismatch = true;
        return flags | WS_PIN_NOT_TRUSTED;
    }
    return 0;
}
