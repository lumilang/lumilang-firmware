/* @req PLG-21
 * A fake of the `websocket` capability. Exactly cap_ws's exposes list.
 *
 * No socket, no TLS and no framing: the wire is ws_wire.c's business and it
 * has its own host test. What this stands in for is the conversation - a
 * connection that opens or refuses for a stated reason, messages the plugin
 * sends, and messages a test has queued for it to receive.
 *
 * Refusing by default, like the rest: an unprogrammed host is unreachable.
 * The pin is honoured the way the real capability describes it, because the
 * certificate decision is the part of this capability a plugin has visible
 * behaviour about - with no pin the fingerprint is reported into `seen`, and
 * with a pin that does not match the queued certificate the open fails with
 * CAP_WS_PIN_MISMATCH before `path` (which carries the token) is used.
 *
 * @mirrors plugin/caps/cap_ws/cap_ws.c
 *   refuse  nobody is listening there  -> NULL, and `why` is the reason a
 *                                         test programmed, CAP_WS_UNREACHABLE
 *                                         until it does
 *   refuse  the pin does not match     -> NULL, CAP_WS_PIN_MISMATCH, decided
 *                                         before `path` is used, so the token
 *                                         in it never leaves the panel
 *   accept  no pin was supplied        -> opens, and the peer's fingerprint is
 *                                         written into `seen` for the plugin
 *                                         to show and remember
 *   ok      `why` on a successful open -> CAP_WS_OK, written rather than left
 *                                         holding whatever the caller had
 *   refuse  send or recv on a closed
 *           or NULL connection         -> -1
 *   answer  recv with nothing queued   -> 0, which is "nothing arrived in
 *                                         time" and not an error; a plugin
 *                                         that treats 0 as a failure would
 *                                         drop the connection on every idle
 *                                         poll
 *   accept  close of NULL              -> ignored, and a second close is too
 *
 * What is deliberately not modelled: the upgrade handshake and the frame
 * codec, which are ws_wire.c's and carry their own host test, and the TLS
 * handshake. So CAP_WS_TLS_FAILED and CAP_WS_REFUSED are reachable here only
 * by a test programming them through fake_ws_fail() - the double never
 * decides them for itself, because it has nothing to decide them from.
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

cap_ws_t *cap_ws_open(const char *host, int port, const char *path, bool tls,
                      const uint8_t pin[32], uint8_t seen[32], int timeout_ms,
                      cap_ws_err_t *why)
{
    (void) path;
    (void) timeout_ms;

    if (!s_reachable || !host || strcmp(host, s_host) != 0 || port != s_port) {
        if (why) *why = s_fail;
        return NULL;
    }

    if (tls && s_have_cert) {
        if (pin && memcmp(pin, s_cert, sizeof(s_cert)) != 0) {
            /* Before the upgrade, so `path` is never sent. */
            if (why) *why = CAP_WS_PIN_MISMATCH;
            return NULL;
        }
        if (!pin && seen) memcpy(seen, s_cert, sizeof(s_cert));
    }

    if (why) *why = CAP_WS_OK;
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
