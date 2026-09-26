/* @req PLG-21
 * A fake of `websocket`: exactly cap_ws's exposes list; no socket, TLS or
 * framing. A queued certificate is self-signed.
 *
 * @mirrors plugin/caps/cap_ws/cap_ws.c
 *   refuse  no usable mode or pin      -> NULL, CAP_WS_TLS_FAILED, unconnected
 *   refuse  nobody listening there     -> NULL, fake_ws_fail()'s reason
 *   refuse  CAP_WS_TLS, self-signed    -> NULL, CAP_WS_TLS_FAILED
 *   refuse  PINNED, another cert       -> NULL, CAP_WS_PIN_MISMATCH
 *   accept  TOFU or PINNED             -> fingerprint in `seen`
 *   refuse  send/recv closed or NULL   -> -1; recv with nothing queued is 0
 * REFUSED and handshake failures come only from fake_ws_fail().
 */
#include "cap_ws.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_Q 16

struct cap_ws { int open; };

static struct cap_ws s_conn;

static char      s_host[64];
static int       s_port = -1;
static bool      s_reachable;
static cap_ws_err_t s_fail = CAP_WS_UNREACHABLE;
static bool      s_have_cert;
static uint8_t   s_cert[32];

static char s_sent[MAX_Q][512];
static int  s_nsent;
static char s_inbox[MAX_Q][512];
static int  s_nin, s_in_read;

void fake_ws_reset(void)
{
    s_conn.open = 0;
    s_host[0] = '\0';
    s_port = -1;
    s_reachable = false;
    s_fail = CAP_WS_UNREACHABLE;
    s_have_cert = false;
    memset(s_cert, 0, sizeof(s_cert));
    s_nsent = s_nin = s_in_read = 0;
}

/* --- the capability's own surface ------------------------------------- */

static bool usable(cap_ws_mode_t mode, const uint8_t *pin)
{
    return mode == CAP_WS_PLAIN || mode == CAP_WS_TLS || mode == CAP_WS_TLS_TOFU
        || (mode == CAP_WS_TLS_PINNED && pin);
}

/* What the handshake makes of the queued certificate in `mode`. */
static cap_ws_err_t verdict(cap_ws_mode_t mode, const uint8_t *pin, uint8_t *seen)
{
    if (mode == CAP_WS_PLAIN || !s_have_cert) return CAP_WS_OK;
    if (mode == CAP_WS_TLS) return CAP_WS_TLS_FAILED;
    if (seen) memcpy(seen, s_cert, sizeof(s_cert));
    if (mode == CAP_WS_TLS_PINNED && memcmp(pin, s_cert, sizeof(s_cert)) != 0) {
        return CAP_WS_PIN_MISMATCH;
    }
    return CAP_WS_OK;
}

cap_ws_t *cap_ws_open(const char *host, int port, const char *path,
                      cap_ws_mode_t mode, const uint8_t pin[32], uint8_t seen[32],
                      int timeout_ms, cap_ws_err_t *why)
{
    (void) path;
    (void) timeout_ms;

    cap_ws_err_t err = CAP_WS_TLS_FAILED;
    if (usable(mode, pin)) {
        bool here = s_reachable && host && strcmp(host, s_host) == 0 && port == s_port;
        err = here ? verdict(mode, pin, seen) : s_fail;
    }
    if (why) *why = err;
    if (err != CAP_WS_OK) return NULL;
    s_conn.open = 1;
    return &s_conn;
}

int cap_ws_send(cap_ws_t *ws, const char *text)
{
    if (!ws || !ws->open) return -1;
    if (s_nsent < MAX_Q) {
        snprintf(s_sent[s_nsent], sizeof(s_sent[s_nsent]), "%s", text ? text : "");
        s_nsent++;
    }
    return 0;
}

int cap_ws_recv(cap_ws_t *ws, char *buf, size_t len, int timeout_ms)
{
    (void) timeout_ms;
    if (!ws || !ws->open) return -1;
    if (s_in_read >= s_nin) return 0;            /* nothing arrived in time */
    snprintf(buf, len, "%s", s_inbox[s_in_read++]);
    return (int) strlen(buf);
}

void cap_ws_close(cap_ws_t *ws)
{
    if (ws) ws->open = 0;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_ws_listen(const char *host, int port)
{
    snprintf(s_host, sizeof(s_host), "%s", host ? host : "");
    s_port = port;
    s_reachable = true;
}

void fake_ws_fail(cap_ws_err_t why)
{
    s_reachable = false;
    s_fail = why;
}

/* The certificate the peer will present, as 32 raw bytes. */
void fake_ws_set_cert(const uint8_t cert[32])
{
    if (!cert) { s_have_cert = false; return; }
    memcpy(s_cert, cert, sizeof(s_cert));
    s_have_cert = true;
}

/* Queue a message for the plugin's next recv(). */
void fake_ws_feed(const char *text)
{
    if (s_nin >= MAX_Q) return;
    snprintf(s_inbox[s_nin], sizeof(s_inbox[s_nin]), "%s", text ? text : "");
    s_nin++;
}

int fake_ws_sent_count(void) { return s_nsent; }

const char *fake_ws_sent_at(int i)
{
    return (i >= 0 && i < s_nsent) ? s_sent[i] : NULL;
}

const char *fake_ws_last_sent(void)
{
    return s_nsent ? s_sent[s_nsent - 1] : NULL;
}
