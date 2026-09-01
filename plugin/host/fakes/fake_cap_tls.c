/* @req PLG-21
 * A fake of the `tls` capability. Exactly cap_tls's exposes list.
 *
 * Nothing here authenticates anything. The real capability's whole point is
 * that the stream is authenticated against the bundled root store, and that
 * is precisely the property a fake cannot have: a plugin's certificate
 * handling is not testable at this tier and plugin/host/README.md says so.
 * What is testable is the protocol a plugin speaks over the stream.
 */
#include "cap_tls.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

struct cap_tls_conn { int open; };

#define MAX_ALLOW 4

static char s_allow[MAX_ALLOW][96];
static int  s_nallow;
static char s_feed[4096];
static size_t s_feed_at;
static char s_written[4096];
static size_t s_written_at;
static struct cap_tls_conn s_conn;

void fake_tls_reset(void)
{
    s_nallow = 0;
    s_feed[0] = '\0';
    s_feed_at = 0;
    s_written[0] = '\0';
    s_written_at = 0;
    s_conn.open = 0;
}

/* --- the capability's own surface ------------------------------------- */

cap_tls_conn_t *cap_tls_connect(const char *host, int port, int timeout_ms)
{
    (void) port;
    (void) timeout_ms;
    for (int i = 0; i < s_nallow; i++) {
        if (host && !strcmp(host, s_allow[i])) {
            s_conn.open = 1;
            return &s_conn;
        }
    }
    return NULL;
}

int cap_tls_write(cap_tls_conn_t *c, const void *buf, size_t len)
{
    if (!c || !c->open) return -1;
    size_t room = sizeof(s_written) - 1 - s_written_at;
    size_t n = len < room ? len : room;
    memcpy(s_written + s_written_at, buf, n);
    s_written_at += n;
    s_written[s_written_at] = '\0';
    return (int) len;
}

int cap_tls_read(cap_tls_conn_t *c, void *buf, size_t len)
{
    if (!c || !c->open) return -1;
    size_t left = strlen(s_feed) - s_feed_at;
    size_t n = len < left ? len : left;
    memcpy(buf, s_feed + s_feed_at, n);
    s_feed_at += n;
    return (int) n;
}

void cap_tls_close(cap_tls_conn_t *c)
{
    if (c) c->open = 0;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_tls_allow(const char *host)
{
    if (s_nallow >= MAX_ALLOW) return;
    snprintf(s_allow[s_nallow], sizeof(s_allow[0]), "%s", host ? host : "");
    s_nallow++;
}

void fake_tls_feed(const char *bytes)
{
    snprintf(s_feed, sizeof(s_feed), "%s", bytes ? bytes : "");
    s_feed_at = 0;
}

const char *fake_tls_written(void) { return s_written; }
