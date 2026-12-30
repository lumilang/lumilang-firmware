/*
 * Capability `websocket`; include/cap_ws.h is the contract and its TLS modes.
 * A message is read whole: the caller's timeout covers the wait for a frame to
 * begin, FRAME_TIMEOUT_MS the rest of it, and a frame that stalls half-way
 * kills the connection because lost frame alignment cannot be recovered.
 */
/* @req PLG-22 */
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
/* IDF v6.1's mbedtls (v4, tf-psa-crypto) moved this public header under
 * private/; mbedtls_sha256() itself is unchanged and still links - esp32s3's
 * hardware-SHA config (esp_config.h) undefs MBEDTLS_SHA1_C but leaves
 * MBEDTLS_SHA256_C alone. @req PLG-22 */
#include "mbedtls/private/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
/* SHA-1's legacy one-shot (mbedtls_sha1()) is compiled out entirely on a
 * target with hardware SHA (esp_config.h undefs MBEDTLS_SHA1_C so the PSA
 * accelerator driver is used instead) - psa_hash_compute() is the routed
 * replacement; panel_ota_mqtt.c hit the same split for SHA-256 streaming
 * and already established psa_crypto_init() runs at boot, no call needed
 * here. @req PLG-22 */
#include "psa/crypto.h"

#include "cap_tcp.h"
#include "cap_ws.h"
#include "ws_wire.h"

/* ws_wire.h names mbedTLS's flags without including mbedTLS; the host test
 * relies on these being the same numbers the handshake reads. */
_Static_assert(WS_PIN_NOT_TRUSTED == MBEDTLS_X509_BADCERT_NOT_TRUSTED, "pin flag");
_Static_assert(WS_PIN_OTHER == MBEDTLS_X509_BADCERT_OTHER, "pin flag");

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
/* Certificate trust (pinned and first-use modes)                           */
/* ------------------------------------------------------------------------ */

/* esp_tls's attach hook takes no user pointer, so the mode and pin live here
 * under a mutex held across the handshake: one TLS handshake at a time. */
static SemaphoreHandle_t s_pin_lock;
static struct {
    cap_ws_mode_t mode;
    const uint8_t *pin;
    ws_pin_state_t st;
} s_vrfy;
/* mbedTLS wants a chain pointer and walks it empty; made on the first pinned
 * handshake, in PSRAM where there is some. */
static mbedtls_x509_crt *s_dummy_ca;

/* The decision is ws_pin_decide (ws_wire.c), where a host test can see it;
 * this is only the hashing and the plumbing around it. */
static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void) ctx;
    uint8_t fp[32];
    const uint8_t *hashed = NULL;
    if (depth == 0 && mbedtls_sha256(crt->raw.p, crt->raw.len, fp, 0) == 0) {
        hashed = fp;
    }
    *flags = ws_pin_decide(s_vrfy.mode, depth, hashed, s_vrfy.pin, *flags, &s_vrfy.st);
    return 0;
}

/* Under s_pin_lock. Left NULL when there is no room: the handshake then fails and says so. */
static void make_dummy_ca(void)
{
    if (!s_dummy_ca && (s_dummy_ca = heap_caps_malloc_prefer(sizeof(*s_dummy_ca), 2, MALLOC_CAP_SPIRAM,
                                                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) {
        mbedtls_x509_crt_init(s_dummy_ca);
    }
}

static esp_err_t pin_attach(void *conf)
{
    mbedtls_ssl_config *c = (mbedtls_ssl_config *) conf;
    mbedtls_ssl_conf_ca_chain(c, s_dummy_ca, NULL);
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
    uint8_t *frame = malloc(len + WS_FRAME_OVERHEAD);
    if (!frame) {
        return -1;
    }
    /* The layout is ws_frame_encode's; the only thing this side adds is a
     * mask the peer cannot predict, which is what the mask is for. */
    size_t n = ws_frame_encode(opcode, payload, len, esp_random(), frame,
                               len + WS_FRAME_OVERHEAD);
    int rc = n ? io_write(ws, frame, n) : -1;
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
    ws_head_t hd;
    ws_head_parse(h, &hd);
    *fin = hd.fin;
    *opcode = hd.opcode;
    size_t plen = hd.len;
    if (hd.ext) {
        uint8_t e[8];
        if (io_read_n(ws, e, hd.ext, FRAME_TIMEOUT_MS) <= 0) {
            return -1;
        }
        if (!ws_ext_len(e, hd.ext, &plen)) {
            ws->dead = true;
            return -1;
        }
    }
    uint8_t mask[4] = { 0 };
    if (hd.masked && io_read_n(ws, mask, 4, FRAME_TIMEOUT_MS) <= 0) {
        return -1;
    }
    size_t keep = plen < len - 1 ? plen : len - 1;
    if (keep && io_read_n(ws, buf, keep, FRAME_TIMEOUT_MS) <= 0) {
        return -1;
    }
    if (hd.masked) {
        ws_unmask((uint8_t *) buf, keep, mask);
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

    /* Expected accept value: base64(sha1(key + GUID)); `len` serves both calls below. */
    char cat[32 + sizeof(WS_GUID)];
    snprintf(cat, sizeof(cat), "%s%s", key, WS_GUID);
    uint8_t digest[20];
    size_t len = 0;
    if (psa_hash_compute(PSA_ALG_SHA_1, (const uint8_t *) cat, strlen(cat), digest, sizeof(digest), &len) != PSA_SUCCESS) {
        return false;
    }
    char expect[40];
    if (mbedtls_base64_encode((unsigned char *) expect, sizeof(expect), &len, digest, 20) != 0) {
        return false;
    }
    expect[len] = 0;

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
                ok = strncmp(v, expect, len) == 0;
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

static void ws_free(cap_ws_t *ws)
{
    if (ws->tls) {
        esp_tls_conn_destroy(ws->tls);
    } else if (ws->fd >= 0) {
        cap_tcp_close(ws->fd);
    }
    free(ws);
}

/* The TLS connect for a mode ws_tls_setup accepted; fills ws->tls and ws->fd. */
static cap_ws_err_t tls_connect(cap_ws_t *ws, const char *host, int port,
                                cap_ws_mode_t mode, const ws_tls_setup_t *setup,
                                const uint8_t *pin, uint8_t *seen, int timeout_ms)
{
    if (!s_pin_lock) {
        s_pin_lock = xSemaphoreCreateMutex();
    }
    xSemaphoreTake(s_pin_lock, portMAX_DELAY);
    if (!setup->bundle) {
        make_dummy_ca();
    }
    memset(&s_vrfy, 0, sizeof(s_vrfy));
    s_vrfy.mode = mode;
    s_vrfy.pin = pin;

    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = setup->bundle ? esp_crt_bundle_attach : pin_attach,
        .skip_common_name = setup->skip_cn,
        .timeout_ms = timeout_ms,
    };
    ws->tls = esp_tls_init();
    int rc = ws->tls ? esp_tls_conn_new_sync(host, (int) strlen(host), port, &cfg, ws->tls) : -1;
    if (s_vrfy.st.seen_valid && seen) {
        memcpy(seen, s_vrfy.st.seen, 32);
    }
    cap_ws_err_t err = CAP_WS_OK;
    if (rc != 1) {
        /* Refused-certificate flags must not read as UNREACHABLE: callers downgrade on that. */
        int vflags = 0;
        esp_tls_error_handle_t eh;
        if (ws->tls && esp_tls_get_error_handle(ws->tls, &eh) == ESP_OK) {
            esp_tls_get_and_clear_last_error(eh, NULL, &vflags);
        }
        err = s_vrfy.st.mismatch ? CAP_WS_PIN_MISMATCH
            : (s_vrfy.st.seen_valid || vflags) ? CAP_WS_TLS_FAILED
            : CAP_WS_UNREACHABLE;
    }
    xSemaphoreGive(s_pin_lock);
    if (err == CAP_WS_OK && esp_tls_get_conn_sockfd(ws->tls, &ws->fd) != ESP_OK) {
        err = CAP_WS_TLS_FAILED;
    }
    return err;
}

cap_ws_t *cap_ws_open(const char *host, int port, const char *path,
                      cap_ws_mode_t mode, const uint8_t pin[32], uint8_t seen[32],
                      int timeout_ms, cap_ws_err_t *why)
{
    ws_tls_setup_t setup = { 0 };
    cap_ws_err_t err = CAP_WS_TLS_FAILED;
    cap_ws_t *ws = NULL;
    if (mode != CAP_WS_PLAIN && !ws_tls_setup(mode, pin, &setup)) {
        ESP_LOGW(TAG, "<Redact>%s</Redact>:%d: no usable TLS mode or pin", host, port);
        goto out;
    }
    err = CAP_WS_UNREACHABLE;
    if (cap_tcp_up() != ESP_OK || !(ws = calloc(1, sizeof(*ws)))) {
        goto out;
    }
    ws->fd = -1;

    if (mode != CAP_WS_PLAIN) {
        err = tls_connect(ws, host, port, mode, &setup, pin, seen, timeout_ms);
        if (err != CAP_WS_OK) {
            ESP_LOGW(TAG, "<Redact>%s</Redact>:%d: %s", host, port,
                     err == CAP_WS_PIN_MISMATCH ? "certificate is not the pinned one"
                     : err == CAP_WS_TLS_FAILED ? "TLS handshake failed" : "unreachable");
            goto fail;
        }
    } else if ((ws->fd = cap_tcp_connect(host, port, timeout_ms)) < 0) {
        goto fail;
    }

    if (!upgrade(ws, host, port, path, timeout_ms)) {
        err = CAP_WS_REFUSED;
        ESP_LOGW(TAG, "<Redact>%s</Redact>:%d did not upgrade", host, port);
        goto fail;
    }
    err = CAP_WS_OK;
    goto out;

fail:
    ws_free(ws);
    ws = NULL;
out:
    if (why) {
        *why = err;
    }
    return ws;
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
    ws_free(ws);
}
