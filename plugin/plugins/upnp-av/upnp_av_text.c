/*
 * upnp-av, the text half: everything that is a pure function of a string.
 *
 * Split out of upnp_av.c under PLG-20, which asks a plugin to carry a test and
 * a plugin with a reference to be tested against it. The reference for this
 * one is a directory of captured bytes, and every question those bytes answer
 * - what is inside this tag, what does one round of unescaping give, is this
 * reply a fault and what code does it carry, what does a relative controlURL
 * resolve to - is answerable without a socket. Keeping them here is what lets
 * plugin/test/test_sonos_parse.c compile them with cc and no IDF.
 *
 * The parsing is still deliberately crude: a substring search for one tag,
 * not an XML parser. See upnp_av.c for why.
 */
/* @req PLG-3 */
#include "upnp_av_text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool upnp_av_tag(const char *xml, const char *tag, char *out, size_t cap)
{
    if (!xml || !out || cap == 0) {
        return false;
    }
    char open[48];
    snprintf(open, sizeof(open), "<%s>", tag);
    const char *a = strstr(xml, open);
    if (!a) {
        /* An empty element is written <Tag/> or <Tag></Tag> depending on who
         * wrote it; a Sonos does both. Either is "present, empty". */
        snprintf(open, sizeof(open), "<%s/>", tag);
        if (strstr(xml, open)) {
            out[0] = '\0';
            return true;
        }
        return false;
    }
    a += strlen(open);
    const char *b = strchr(a, '<');
    if (!b) {
        return false;
    }
    size_t n = (size_t) (b - a);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, a, n);
    out[n] = '\0';
    return true;
}

void upnp_av_unescape(char *s)
{
    static const struct { const char *ent; char ch; } ents[] = {
        { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' },
        { "&quot;", '"' }, { "&apos;", '\'' },
    };
    char *w = s;
    for (const char *r = s; *r;) {
        if (*r != '&') {
            *w++ = *r++;
            continue;
        }
        bool done = false;
        for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
            size_t n = strlen(ents[i].ent);
            if (strncmp(r, ents[i].ent, n) == 0) {
                *w++ = ents[i].ch;
                r += n;
                done = true;
                break;
            }
        }
        if (done) {
            continue;
        }
        if (r[1] == '#') {
            /* &#NN; and &#xNN; — only the ASCII range is written back, a
             * code point above it becomes '?' rather than mangled UTF-8. */
            char *end;
            long v = (r[2] == 'x' || r[2] == 'X') ? strtol(r + 3, &end, 16)
                                                  : strtol(r + 2, &end, 10);
            if (*end == ';' && end > r + 2) {
                *w++ = (v > 0 && v < 128) ? (char) v : '?';
                r = end + 1;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* scheme://host[:port] of `url`, without the path. */
void uav_base_of(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *slash = strchr(p, '/');
    size_t n = slash ? (size_t) (slash - url) : strlen(url);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, url, n);
    out[n] = '\0';
}

/* Resolve a controlURL, which descriptions give relative to the device root.
 * Written with explicit lengths because a URL that does not fit is cut, and
 * a cut URL should at least be a deliberate cut. */
void uav_absolute(const char *base, const char *rel, char *out, size_t cap)
{
    int lim = (int) cap - 1;
    if (strncmp(rel, "http", 4) == 0) {
        snprintf(out, cap, "%.*s", lim, rel);
        return;
    }
    int n = snprintf(out, cap, "%.*s", lim, base);
    if (n < lim && rel[0] != '/') {
        out[n++] = '/';
        out[n] = '\0';
    }
    if (n < lim) {
        snprintf(out + n, cap - (size_t) n, "%.*s", lim - n, rel);
    }
}

bool uav_fault_code(const char *reply, int *code)
{
    if (code) {
        *code = 0;
    }
    /* The status line is not visible through cap_https - a 500 comes back as
     * a perfectly ordinary body - so the fault element is what a caller has.
     * The prefix varies with whoever wrote the envelope (`s:Fault`, `Fault`,
     * `SOAP-ENV:Fault`), so the closing angle is the stable part. */
    if (!reply || !strstr(reply, "Fault>")) {
        return false;
    }
    char buf[16];
    if (code && upnp_av_tag(reply, "errorCode", buf, sizeof(buf))) {
        *code = atoi(buf);
    }
    return true;
}
