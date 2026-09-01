/* @req PLG-21
 *
 * The `tls` capability's double.
 *
 * @mirrors plugin/caps/cap_tls/cap_tls.c
 *   refuse  the stack is not up      -> NULL
 *   refuse  the handshake failed     -> NULL, and nothing to close
 *   accept  a connection             -> a handle the caller must close
 *   read/write on a NULL handle      -> -1, never a crash
 *   cap_tls_close(NULL)              -> nothing
 *
 * What this cannot be is the part that matters most about the real one. The
 * capability's whole purpose is that the stream is authenticated against the
 * bundled root store; nothing here authenticates anything, so a plugin's
 * certificate handling is not testable at this tier and no test should be
 * written that implies it is. What is testable is the protocol a plugin
 * speaks once the stream exists, and whether it closes what it opened.
 */
#include "cap_tls.h"

#include <stdio.h>
#include <string.h>

#include "cap_tcp.h"
#include "fakes.h"

struct cap_tls_conn { int open; int port; };

#define MAX_ALLOW 8

static char s_allow[MAX_ALLOW][96];
static int  s_nallow;
static char s_feed[8192];
static size_t s_feed_at;
static char s_written[8192];
static size_t s_written_at;
static struct cap_tls_conn s_conn[4];
static int  s_open;
static int  s_last_port = -1;
static bool s_fail_write;

void fake_tls_reset(void)
{
    s_nallow = 0;
    s_feed[0] = '\0';
    s_feed_at = 0;
    s_written[0] = '\0';
    s_written_at = 0;
    memset(s_conn, 0, sizeof(s_conn));
    s_open = 0;
    s_last_port = -1;
    s_fail_write = false;
}

cap_tls_conn_t *cap_tls_connect(const char *host, int port, int timeout_ms)
{
    (void) timeout_ms;
    if (cap_tcp_up() != ESP_OK) {
        return NULL;
    }
    s_last_port = port;
    bool allowed = false;
    for (int i = 0; i < s_nallow; i++) {
        if (host && !strcmp(host, s_allow[i])) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        return NULL;                  /* the handshake did not complete */
    }
    for (size_t i = 0; i < sizeof(s_conn) / sizeof(s_conn[0]); i++) {
        if (!s_conn[i].open) {
            s_conn[i].open = 1;
            s_conn[i].port = port;
            s_open++;
            return &s_conn[i];
        }
    }
    return NULL;
}

int cap_tls_write(cap_tls_conn_t *c, const void *buf, size_t len)
{
    if (!c || !c->open) {
        return -1;
    }
    if (s_fail_write) {
        s_fail_write = false;
        return -1;
    }
    size_t room = sizeof(s_written) - 1 - s_written_at;
    size_t n = len < room ? len : room;
    memcpy(s_written + s_written_at, buf, n);
    s_written_at += n;
    s_written[s_written_at] = '\0';
    return (int) len;
}

int cap_tls_read(cap_tls_conn_t *c, void *buf, size_t len)
{
    if (!c || !c->open) {
        return -1;
    }
    size_t left = strlen(s_feed) - s_feed_at;
    size_t n = len < left ? len : left;
    memcpy(buf, s_feed + s_feed_at, n);
    s_feed_at += n;
    return (int) n;
}

void cap_tls_close(cap_tls_conn_t *c)
{
    if (c && c->open) {
        c->open = 0;
        s_open--;
    }
}

/* ------------------------------------------------------- what a test says */

void fake_tls_allow(const char *host)
{
    if (s_nallow >= MAX_ALLOW) {
        return;
    }
    snprintf(s_allow[s_nallow], sizeof(s_allow[0]), "%s", host ? host : "");
    s_nallow++;
}

void fake_tls_feed(const char *bytes)
{
    snprintf(s_feed, sizeof(s_feed), "%s", bytes ? bytes : "");
    s_feed_at = 0;
}

void fake_tls_fail_write(void) { s_fail_write = true; }
const char *fake_tls_written(void) { return s_written; }
int  fake_tls_open_conns(void) { return s_open; }
int  fake_tls_last_port(void) { return s_last_port; }
