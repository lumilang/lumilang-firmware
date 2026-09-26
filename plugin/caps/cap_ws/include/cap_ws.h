#pragma once
/*
 * Capability `websocket` — text messages out and in; the upgrade, masking,
 * fragments, ping/pong and the close handshake stay behind this header.
 * TLS: CAP_WS_TLS verifies like `tls` (bundle and host name). Pinned and
 * first use are for self-signed appliances and are only ever asked for.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cap_ws cap_ws_t;

typedef enum {
    CAP_WS_PLAIN = 0,    /* ws:// */
    CAP_WS_TLS,          /* wss://, certificate bundle and host name */
    CAP_WS_TLS_PINNED,   /* wss://, only the leaf whose SHA-256 is `pin` */
    CAP_WS_TLS_TOFU,     /* wss://, any leaf; pin `seen` only once the peer is proven */
} cap_ws_mode_t;

typedef enum {
    CAP_WS_OK = 0,
    CAP_WS_UNREACHABLE,   /* nobody accepted the TCP connection */
    CAP_WS_PIN_MISMATCH,  /* the peer's certificate is not the pinned one */
    CAP_WS_TLS_FAILED,    /* the handshake or certificate failed, or no usable mode/pin */
    CAP_WS_REFUSED,       /* the server did not upgrade the connection */
} cap_ws_err_t;

/* `seen` (may be NULL) gets the leaf's SHA-256 in PINNED and TOFU; `path` is
 * never logged, callers put credentials in it. */
cap_ws_t *cap_ws_open(const char *host, int port, const char *path,
                      cap_ws_mode_t mode, const uint8_t pin[32], uint8_t seen[32],
                      int timeout_ms, cap_ws_err_t *why);

/* Send one text message. 0 on success, -1 when the connection is gone. */
int cap_ws_send(cap_ws_t *ws, const char *text);

/* Wait up to timeout_ms for one text message and copy it, NUL-terminated,
 * into buf. Returns its length, 0 when nothing arrived in time, -1 when the
 * peer closed or the connection failed. A message longer than the buffer is
 * truncated to fit; pings are answered without the caller seeing them. */
int cap_ws_recv(cap_ws_t *ws, char *buf, size_t len, int timeout_ms);

/* Send a close frame, give the peer a moment to answer it, drop the socket. */
void cap_ws_close(cap_ws_t *ws);
