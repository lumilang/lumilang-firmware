#pragma once
/*
 * Capability `websocket` — a client that speaks in messages.
 *
 * Four functions. The plugin sees text messages going out and text messages
 * coming in; the HTTP upgrade, the Sec-WebSocket-Accept check, client-side
 * masking, extended lengths, fragment reassembly, ping/pong and the close
 * handshake are all behind this header. A capability that handed out the
 * socket and let each plugin frame its own bytes would not be a boundary, it
 * would be lwIP with an extra name.
 *
 * TLS, and what it means here
 * ---------------------------
 * This is not `tls`. That capability verifies against the root store compiled
 * into the image and offers no way around it, which is right for anything on
 * the internet. Appliances on the local segment present certificates they
 * generated themselves, which no root store can vouch for, and "just skip
 * verification" is the thing this project refuses to do quietly. So the peer
 * is authenticated by a *pin*: the SHA-256 of the certificate it presents.
 *
 *   - With `pin` set, the connection is refused before the HTTP upgrade (and
 *     therefore before anything in `path`, such as a token) is sent, unless
 *     the peer presents exactly that certificate.
 *   - With `pin` NULL the certificate is accepted this once and its
 *     fingerprint is written to `seen`. That is a first-use connection: the
 *     caller must have some other way to know it reached the right device -
 *     for a TV, the owner accepting a prompt on its screen - and should store
 *     the fingerprint as the pin only once that proof is in.
 *
 * The trade is written down rather than hidden: the first connection trusts
 * the network once, every later one trusts only the device it paired with,
 * and a device whose certificate changed is refused with a reason.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct cap_ws cap_ws_t;

typedef enum {
    CAP_WS_OK = 0,
    CAP_WS_UNREACHABLE,   /* nobody accepted the TCP connection */
    CAP_WS_PIN_MISMATCH,  /* the peer's certificate is not the pinned one */
    CAP_WS_TLS_FAILED,    /* the TLS handshake failed for another reason */
    CAP_WS_REFUSED,       /* the server did not upgrade the connection */
} cap_ws_err_t;

/* Connect, complete the TLS handshake when `tls` is set (see above for what
 * `pin` and `seen` mean; both may be NULL for plain ws), then perform the
 * upgrade to `path`. Returns NULL on failure with the reason in `why`.
 *
 * `path` is never logged by this capability: callers put credentials in it. */
cap_ws_t *cap_ws_open(const char *host, int port, const char *path, bool tls,
                      const uint8_t pin[32], uint8_t seen[32], int timeout_ms,
                      cap_ws_err_t *why);

/* Send one text message. 0 on success, -1 when the connection is gone. */
int cap_ws_send(cap_ws_t *ws, const char *text);

/* Wait up to timeout_ms for one text message and copy it, NUL-terminated,
 * into buf. Returns its length, 0 when nothing arrived in time, -1 when the
 * peer closed or the connection failed. A message longer than the buffer is
 * truncated to fit; pings are answered without the caller seeing them. */
int cap_ws_recv(cap_ws_t *ws, char *buf, size_t len, int timeout_ms);

/* Send a close frame, give the peer a moment to answer it, drop the socket. */
void cap_ws_close(cap_ws_t *ws);
