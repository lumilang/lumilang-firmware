/*
 * Capability `websocket` — see include/cap_ws.h for the contract and for why
 * the TLS side pins a fingerprint instead of consulting the root store.
 *
 * The wire format is RFC 6455's short form: a two-byte header, an extended
 * length for payloads of 126 bytes and up, a four-byte mask on everything the
 * client sends, and control frames that must be answered. Messages on the
 * devices this serves are a few hundred bytes of JSON, so there is no
 * streaming interface - a message is read whole or not at all.
 *
 * Reads are bounded twice: the caller's timeout covers the wait for a message
 * to begin, and a short fixed one covers the rest of a frame once its first
 * byte has arrived. A frame that stalls half-way is treated as a dead
 * connection rather than waited on, because a client that has lost frame
 * alignment can never recover it.
 */
/* @req PLG-21 */
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include "cap_tcp.h"
#include "cap_ws.h"

static const char *TAG = "cap.ws";

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define FRAME_TIMEOUT_MS 2000      /* the rest of a frame, once it has begun */
#define HANDSHAKE_MAX 2048         /* an upgrade reply larger than this is not one */
#define PEND_MAX 512               /* bytes that arrived stuck to the upgrade reply */

struct cap_ws {
    int fd;                /* plain: the socket. TLS: the socket under tls, for select */
    esp_tls_t *tls;
    bool dead;
    uint8_t pend[PEND_MAX];
    size_t pend_len;
};

/* ------------------------------------------------------------------------ */
/* Certificate pinning                                                       */
/* ------------------------------------------------------------------------ */

/* esp_tls lets a caller attach a verifier to the mbedTLS config but gives that
 * attach function no user pointer, so the pin for the connection being opened
 * sits in a static guarded by a mutex held across the whole handshake. One
 * TLS handshake at a time through this capability is a price nothing here
 * notices. */
static SemaphoreHandle_t s_pin_lock;
static struct {
    const uint8_t *pin;
    uint8_t seen[32];
    bool seen_valid;
    bool mismatch;
} s_vrfy;
static mbedtls_x509_crt s_dummy_ca;   /* mbedTLS wants a chain pointer; never consulted */

static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void) ctx;
    if (depth != 0) {
        /* Only the leaf carries the identity we pin. Whatever chain the peer
         * sent above it is neither trusted nor needed. */
        *flags = 0;
        return 0;
    }
    uint8_t fp[32];
    if (mbedtls_sha256(crt->raw.p, crt->raw.len, fp, 0) != 0) {
        *flags |= MBEDTLS_X509_BADCERT_OTHER;
        return 0;
    }
    memcpy(s_vrfy.seen, fp, sizeof(fp));
    s_vrfy.seen_valid = true;
    if (s_vrfy.pin && memcmp(fp, s_vrfy.pin, sizeof(fp)) != 0) {
        /* Leave the flags as mbedTLS set them (self-signed, unknown issuer)
         * and add ours; the handshake fails and nothing above TLS is sent. */
        s_vrfy.mismatch = true;
        *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
        return 0;
    }
    /* Pinned and matching, or first use: this certificate is the peer. */
    *flags = 0;
    return 0;
}

static esp_err_t pin_attach(void *conf)
{
    mbedtls_ssl_config *c = (mbedtls_ssl_config *) conf;
    mbedtls_ssl_conf_ca_chain(c, &s_dummy_ca, NULL);
    mbedtls_ssl_conf_verify(c, verify_cb, NULL);
    return ESP_OK;
}

/* ------------------------------------------------------------------------ */
/* Bytes in and out                                                          */
/* ------------------------------------------------------------------------ */

static int io_write(cap_ws_t *ws, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        int n = ws->tls ? esp_tls_conn_write(ws->tls, p, len)
                        : send(ws->fd, p, len, 0);
        if (n <= 0) {
            ws->dead = true;
            return -1;
        }
        p += n;
        len -= (size_t) n;
    }
    return 0;
}

/* Up to len bytes, waiting at most timeout_ms for the first of them.
 * Returns bytes read, 0 on timeout, -1 when the connection is gone. */
static int io_read_some(cap_ws_t *ws, void *buf, size_t len, int timeout_ms)
{
    if (ws->pend_len) {
        size_t n = ws->pend_len < len ? ws->pend_len : len;
        memcpy(buf, ws->pend, n);
        memmove(ws->pend, ws->pend + n, ws->pend_len - n);
        ws->pend_len -= n;
        return (int) n;
    }
    /* TLS may already hold decrypted bytes the socket knows nothing about. */
    if (!(ws->tls && esp_tls_get_bytes_avail(ws->tls) > 0)) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(ws->fd, &r);
        struct timeval tv = { .tv_sec = timeout_ms / 1000,
                              .tv_usec = (timeout_ms % 1000) * 1000 };
        int s = select(ws->fd + 1, &r, NULL, NULL, &tv);
        if (s == 0) {
            return 0;
        }
        if (s < 0) {
            ws->dead = true;
            return -1;
        }
    }
    int n = ws->tls ? (int) esp_tls_conn_read(ws->tls, buf, len)
                    : (int) recv(ws->fd, buf, len, 0);
    if (n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE) {
        return 0;
    }
    if (n <= 0) {
        ws->dead = true;
        return -1;
    }
    return n;
}

/* Exactly len bytes or failure. */
static int io_read_n(cap_ws_t *ws, void *buf, size_t len, int first_timeout_ms)
{
    uint8_t *p = buf;
    int timeout = first_timeout_ms;
    while (len) {
        int n = io_read_some(ws, p, len, timeout);
        if (n == 0) {
            if (p == (uint8_t *) buf) {
                return 0;   /* nothing began; not an error */
            }
            ws->dead = true;    /* a frame that stalled half-way */
            return -1;
        }
        if (n < 0) {
            return -1;
        }
        p += n;
        len -= (size_t) n;
        timeout = FRAME_TIMEOUT_MS;
    }
    return 1;
}

/* Skip len bytes we have no room for. */
static int io_discard(cap_ws_t *ws, size_t len)
{
    uint8_t sink[64];
    while (len) {
        size_t n = len < sizeof(sink) ? len : sizeof(sink);
        if (io_read_n(ws, sink, n, FRAME_TIMEOUT_MS) <= 0) {
            ws->dead = true;
            return -1;
        }
        len -= n;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Frames                                                                    */
/* ------------------------------------------------------------------------ */

static int send_frame(cap_ws_t *ws, uint8_t opcode, const void *payload, size_t len)
{
    if (ws->dead) {
        return -1;
    }
    if (len > 65535) {
        return -1;      /* nothing this serves sends a message that size */
    }
    uint8_t *frame = malloc(len + 8);
    if (!frame) {
        return -1;
    }
    size_t i = 0;
    frame[i++] = 0x80 | opcode;                 /* FIN, one frame per message */
    if (len < 126) {
        frame[i++] = 0x80 | (uint8_t) len;      /* client frames are masked */
    } else {
        frame[i++] = 0x80 | 126;
        frame[i++] = (uint8_t) (len >> 8);
        frame[i++] = (uint8_t) len;
    }
    uint32_t r = esp_random();
    uint8_t mask[4] = { r >> 24, r >> 16, r >> 8, r };
    memcpy(frame + i, mask, 4);
    i += 4;
    const uint8_t *p = payload;
    for (size_t k = 0; k < len; k++) {
        frame[i + k] = p[k] ^ mask[k & 3];
    }
    int rc = io_write(ws, frame, i + len);
    free(frame);
    return rc;
}

/* One frame into buf. Returns 1 with the payload (possibly truncated to
 * len-1) and its kept length in *out, 0 on timeout before the frame began,
 * -1 on failure. */
static int recv_frame(cap_ws_t *ws, uint8_t *opcode, bool *fin, char *buf,
                      size_t len, int timeout_ms, size_t *out)
{
    uint8_t h[2];
    int rc = io_read_n(ws, h, 2, timeout_ms);
    if (rc <= 0) {
        return rc;
    }
    *fin = (h[0] & 0x80) != 0;
    *opcode = h[0] & 0x0f;
    bool masked = (h[1] & 0x80) != 0;
    size_t plen = h[1] & 0x7f;
    if (plen == 126) {
        uint8_t e[2];
        if (io_read_n(ws, e, 2, FRAME_TIMEOUT_MS) <= 0) {
            return -1;
        }
        plen = ((size_t) e[0] << 8) | e[1];
    } else if (plen == 127) {
        uint8_t e[8];
        if (io_read_n(ws, e, 8, FRAME_TIMEOUT_MS) <= 0) {
            return -1;
        }
        /* Anything needing the top four bytes is not for this device. */
        if (e[0] | e[1] | e[2] | e[3]) {
            ws->dead = true;
            return -1;
        }
        plen = ((size_t) e[4] << 24) | ((size_t) e[5] << 16) | ((size_t) e[6] << 8) | e[7];
    }
    uint8_t mask[4] = { 0 };
    if (masked && io_read_n(ws, mask, 4, FRAME_TIMEOUT_MS) <= 0) {
        return -1;
    }
    size_t keep = plen < len - 1 ? plen : len - 1;
    if (keep && io_read_n(ws, buf, keep, FRAME_TIMEOUT_MS) <= 0) {
        return -1;
    }
    if (masked) {
        for (size_t k = 0; k < keep; k++) {
            buf[k] ^= mask[k & 3];
        }
    }
    if (plen > keep && io_discard(ws, plen - keep) < 0) {
        return -1;
    }
    buf[keep] = 0;
    *out = keep;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Handshake                                                                 */
/* ------------------------------------------------------------------------ */

static bool upgrade(cap_ws_t *ws, const char *host, int port, const char *path,
                    int timeout_ms)
{
    uint8_t nonce[16];
    for (int i = 0; i < 16; i += 4) {
        uint32_t r = esp_random();
        memcpy(nonce + i, &r, 4);
    }
    char key[32];
    size_t klen = 0;
    if (mbedtls_base64_encode((unsigned char *) key, sizeof(key), &klen, nonce, 16) != 0) {
        return false;
    }
    key[klen] = 0;

    char req[512];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\n"
                     "\r\n",
                     path, host, port, key);
    if (n < 0 || n >= (int) sizeof(req) || io_write(ws, req, (size_t) n) < 0) {
        return false;
    }

    /* Expected accept value: base64(sha1(key + GUID)). */
    char cat[32 + sizeof(WS_GUID)];
    snprintf(cat, sizeof(cat), "%s%s", key, WS_GUID);
    uint8_t digest[20];
    if (mbedtls_sha1((const unsigned char *) cat, strlen(cat), digest) != 0) {
        return false;
    }
    char expect[40];
    size_t elen = 0;
    if (mbedtls_base64_encode((unsigned char *) expect, sizeof(expect), &elen, digest, 20) != 0) {
        return false;
    }
    expect[elen] = 0;

    /* Read the reply up to the blank line; whatever follows is frame data. */
    char *reply = malloc(HANDSHAKE_MAX + 1);
    if (!reply) {
        return false;
    }
    size_t got = 0;
    char *end = NULL;
    while (!end) {
        if (got >= HANDSHAKE_MAX) {
            free(reply);
            return false;
        }
        int r = io_read_some(ws, reply + got, HANDSHAKE_MAX - got,
                             got ? FRAME_TIMEOUT_MS : timeout_ms);
        if (r <= 0) {
            free(reply);
            return false;
        }
        got += (size_t) r;
        reply[got] = 0;
        end = strstr(reply, "\r\n\r\n");
    }
    size_t hdr_len = (size_t) (end + 4 - reply);
    size_t rest = got - hdr_len;
    if (rest > PEND_MAX) {
        rest = PEND_MAX;    /* a server that floods before we ask is not one we follow */
    }
    memcpy(ws->pend, reply + hdr_len, rest);
    ws->pend_len = rest;

    bool ok = strncmp(reply, "HTTP/1.1 101", 12) == 0;
    if (ok) {
        ok = false;
        /* Header names are case-insensitive; scan line by line. */
        for (char *line = reply; line && line < end; ) {
            char *nl = strstr(line, "\r\n");
            if (!nl) {
                break;
            }
            *nl = 0;
            if (strncasecmp(line, "Sec-WebSocket-Accept:", 21) == 0) {
                char *v = line + 21;
                while (*v == ' ' || *v == '\t') {
                    v++;
                }
                ok = strncmp(v, expect, elen) == 0;
                break;
            }
            line = nl + 2;
        }
    }
    free(reply);
    return ok;
}

/* ------------------------------------------------------------------------ */
/* Public surface                                                            */
/* ------------------------------------------------------------------------ */

cap_ws_t *cap_ws_open(const char *host, int port, const char *path, bool tls,
                      const uint8_t pin[32], uint8_t seen[32], int timeout_ms,
                      cap_ws_err_t *why)
{
    cap_ws_err_t err = CAP_WS_UNREACHABLE;
    if (why) {
        *why = err;
    }
    if (cap_tcp_up() != ESP_OK) {
        return NULL;
    }
    cap_ws_t *ws = calloc(1, sizeof(*ws));
    if (!ws) {
        return NULL;
    }
    ws->fd = -1;

    if (tls) {
        if (!s_pin_lock) {
            s_pin_lock = xSemaphoreCreateMutex();
            mbedtls_x509_crt_init(&s_dummy_ca);
        }
        xSemaphoreTake(s_pin_lock, portMAX_DELAY);
        memset(&s_vrfy, 0, sizeof(s_vrfy));
        s_vrfy.pin = pin;

        /* The certificate names whatever the device felt like; the pin is the
         * identity check, so the common name is not asked to match the host. */
        esp_tls_cfg_t cfg = {
            .crt_bundle_attach = pin_attach,
            .skip_common_name = true,
            .timeout_ms = timeout_ms,
        };
        ws->tls = esp_tls_init();
        int rc = ws->tls ? esp_tls_conn_new_sync(host, (int) strlen(host), port, &cfg, ws->tls) : -1;
        if (s_vrfy.seen_valid && seen) {
            memcpy(seen, s_vrfy.seen, 32);
        }
        if (rc != 1) {
            err = s_vrfy.mismatch ? CAP_WS_PIN_MISMATCH
                : s_vrfy.seen_valid ? CAP_WS_TLS_FAILED
                : CAP_WS_UNREACHABLE;
            xSemaphoreGive(s_pin_lock);
            ESP_LOGW(TAG, "%s:%d: %s", host, port,
                     err == CAP_WS_PIN_MISMATCH ? "certificate is not the pinned one"
                     : err == CAP_WS_TLS_FAILED ? "TLS handshake failed" : "unreachable");
            goto fail;
        }
        xSemaphoreGive(s_pin_lock);
        if (esp_tls_get_conn_sockfd(ws->tls, &ws->fd) != ESP_OK) {
            err = CAP_WS_TLS_FAILED;
            goto fail;
        }
    } else {
        ws->fd = cap_tcp_connect(host, port, timeout_ms);
        if (ws->fd < 0) {
            goto fail;
        }
    }

    if (!upgrade(ws, host, port, path, timeout_ms)) {
        err = CAP_WS_REFUSED;
        ESP_LOGW(TAG, "%s:%d did not upgrade", host, port);
        goto fail;
    }
    if (why) {
        *why = CAP_WS_OK;
    }
    return ws;

fail:
    if (why) {
        *why = err;
    }
    if (ws->tls) {
        esp_tls_conn_destroy(ws->tls);
    } else if (ws->fd >= 0) {
        cap_tcp_close(ws->fd);
    }
    free(ws);
    return NULL;
}

int cap_ws_send(cap_ws_t *ws, const char *text)
{
    if (!ws || ws->dead) {
        return -1;
    }
    return send_frame(ws, 0x1, text, strlen(text));
}

int cap_ws_recv(cap_ws_t *ws, char *buf, size_t len, int timeout_ms)
{
    if (!ws || ws->dead || len < 2) {
        return -1;
    }
    size_t have = 0;    /* bytes of a fragmented message assembled so far */
    for (;;) {
        uint8_t op;
        bool fin;
        size_t n = 0;
        int rc = recv_frame(ws, &op, &fin, buf + have, len - have, timeout_ms, &n);
        if (rc < 0) {
            return -1;
        }
        if (rc == 0) {
            if (have) {
                ws->dead = true;    /* a message that stalled between fragments */
                return -1;
            }
            return 0;   /* nothing began within the caller's time */
        }
        switch (op) {
        case 0x0:   /* continuation */
        case 0x1:   /* text */
        case 0x2:   /* binary: delivered the same way; the caller asked for messages */
            have += n;
            if (fin) {
                buf[have] = 0;
                return (int) have;
            }
            if (have >= len - 1) {
                buf[len - 1] = 0;   /* truncated; the rest is discarded as it arrives */
                have = len - 1;
            }
            break;
        case 0x8:   /* close: answer it and report the end */
            send_frame(ws, 0x8, NULL, 0);
            ws->dead = true;
            return -1;
        case 0x9:   /* ping */
            send_frame(ws, 0xA, buf + have, n);
            buf[have] = 0;
            break;
        default:    /* pong or reserved: nothing to do */
            buf[have] = 0;
            break;
        }
    }
}

void cap_ws_close(cap_ws_t *ws)
{
    if (!ws) {
        return;
    }
    if (!ws->dead) {
        send_frame(ws, 0x8, NULL, 0);
        /* Give the peer its close frame; do not insist on it. */
        char sink[64];
        uint8_t op;
        bool fin;
        size_t n;
        for (int i = 0; i < 4 && !ws->dead; i++) {
            if (recv_frame(ws, &op, &fin, sink, sizeof(sink), 200, &n) <= 0 || op == 0x8) {
                break;
            }
        }
    }
    if (ws->tls) {
        esp_tls_conn_destroy(ws->tls);
    } else if (ws->fd >= 0) {
        cap_tcp_close(ws->fd);
    }
    free(ws);
}
