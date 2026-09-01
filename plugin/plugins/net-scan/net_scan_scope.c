/*
 * Scope arithmetic and audit formatting. No sockets, no IDF, no allocation.
 *
 * This file is the reason "a target outside scope is refused before any packet
 * is sent" can be tested at all: the decision is here, the packet is in
 * net_scan.c, and plugin/test/test_net_scan.c compiles this half on a host and
 * asks it the questions an auditor would.
 */
/* @req NET-2 */
#include "net_scan_scope.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ns_parse_ipv4(const char *s, uint32_t *out)
{
    uint32_t ip = 0;
    if (!s || !*s) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        if (i) {
            if (*s != '.') {
                return false;
            }
            s++;
        }
        if (*s < '0' || *s > '9') {
            return false;
        }
        /* Bounded by digits rather than by value alone: "1.2.3.0004" is a typo
         * somebody made, not an address, and accepting it would silently scan
         * a different host than the one on the authorisation. */
        int v = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s - '0');
            s++;
            if (++digits > 3 || v > 255) {
                return false;
            }
        }
        ip = (ip << 8) | (uint32_t) v;
    }
    if (*s) {
        return false;
    }
    *out = ip;
    return true;
}

void ns_ip_str(uint32_t ip, char *out, size_t n)
{
    snprintf(out, n, "%u.%u.%u.%u", (unsigned) ((ip >> 24) & 0xff),
             (unsigned) ((ip >> 16) & 0xff), (unsigned) ((ip >> 8) & 0xff),
             (unsigned) (ip & 0xff));
}

static uint32_t mask_of(int prefix)
{
    return prefix == 0 ? 0u : (0xffffffffu << (32 - prefix));
}

/* One "a.b.c.d" or "a.b.c.d/p" token. */
static bool parse_net(const char *tok, size_t len, ns_net_t *out,
                      char *err, size_t errn)
{
    char buf[32];
    if (len == 0 || len >= sizeof(buf)) {
        snprintf(err, errn, "%.*s is not an address or a CIDR", (int) len, tok);
        return false;
    }
    memcpy(buf, tok, len);
    buf[len] = '\0';

    int prefix = 32;
    char *slash = strchr(buf, '/');
    if (slash) {
        *slash = '\0';
        char *end = NULL;
        long p = strtol(slash + 1, &end, 10);
        if (!end || *end || p < 0 || p > 32) {
            snprintf(err, errn, "%s/%s: a prefix is 0..32", buf, slash + 1);
            return false;
        }
        prefix = (int) p;
    }
    uint32_t ip;
    if (!ns_parse_ipv4(buf, &ip)) {
        snprintf(err, errn, "%s is not an IPv4 address", buf);
        return false;
    }
    out->prefix = prefix;
    out->mask = mask_of(prefix);
    out->base = ip & out->mask;
    return true;
}

static bool add_port(ns_scope_t *sc, long p, char *err, size_t errn)
{
    if (p <= 0 || p > 65535) {
        snprintf(err, errn, "port %ld is out of bounds", p);
        return false;
    }
    for (int i = 0; i < sc->n_ports; i++) {
        if (sc->ports[i] == (uint16_t) p) {
            return true;
        }
    }
    if (sc->n_ports >= NS_MAX_PORTS) {
        snprintf(err, errn, "a scope carries at most %d ports; this one asks "
                 "for more", NS_MAX_PORTS);
        return false;
    }
    sc->ports[sc->n_ports++] = (uint16_t) p;
    return true;
}

static bool parse_ports(ns_scope_t *sc, const char *spec, char *err, size_t errn)
{
    if (!spec || !*spec || !strcmp(spec, "-")) {
        return true;    /* no port is authorised, which is a real answer */
    }
    const char *p = spec;
    while (*p) {
        char *end = NULL;
        long lo = strtol(p, &end, 10);
        if (end == p) {
            snprintf(err, errn, "%s is not a port list", spec);
            return false;
        }
        long hi = lo;
        p = end;
        if (*p == '-') {
            hi = strtol(p + 1, &end, 10);
            if (end == p + 1) {
                snprintf(err, errn, "%s is not a port range", spec);
                return false;
            }
            p = end;
        }
        if (hi < lo) {
            snprintf(err, errn, "port range %ld-%ld runs backwards", lo, hi);
            return false;
        }
        for (long q = lo; q <= hi; q++) {
            if (!add_port(sc, q, err, errn)) {
                return false;
            }
        }
        if (*p == ',') {
            p++;
        } else if (*p) {
            snprintf(err, errn, "%s is not a port list", spec);
            return false;
        }
    }
    return true;
}

bool ns_scope_parse(ns_scope_t *sc, const char *label, const char *nets,
                    const char *ports, char *err, size_t errn)
{
    uint32_t gen = sc->generation;
    memset(sc, 0, sizeof(*sc));
    sc->generation = gen;
    err[0] = '\0';

    if (!nets || !*nets) {
        snprintf(err, errn, "a scope must name at least one network or host. "
                 "There is no wildcard and no default: nothing here scans an "
                 "address nobody wrote down.");
        return false;
    }
    /* "any", "all", "0.0.0.0/0" are the three ways somebody tries to write the
     * wildcard NET-2 says does not exist. The last one parses, so it is
     * refused by value rather than by spelling. */
    const char *p = nets;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t) (comma - p) : strlen(p);
        if (sc->n_nets >= NS_MAX_NETS) {
            snprintf(err, errn, "a scope carries at most %d networks",
                     NS_MAX_NETS);
            return false;
        }
        if (!parse_net(p, len, &sc->nets[sc->n_nets], err, errn)) {
            return false;
        }
        if (sc->nets[sc->n_nets].prefix < 16) {
            char ip[16];
            ns_ip_str(sc->nets[sc->n_nets].base, ip, sizeof(ip));
            snprintf(err, errn, "%s/%d is %s of the address space. A scope is "
                     "an authorisation somebody signed, not a direction to "
                     "look in; /16 is the widest this accepts.",
                     ip, sc->nets[sc->n_nets].prefix,
                     sc->nets[sc->n_nets].prefix == 0 ? "all" : "a large slice");
            return false;
        }
        sc->n_nets++;
        p = comma ? comma + 1 : p + len;
    }
    if (!parse_ports(sc, ports, err, errn)) {
        return false;
    }
    if (!label || !*label) {
        snprintf(err, errn, "a scope must carry a label naming the "
                 "authorisation it came from");
        return false;
    }
    snprintf(sc->label, sizeof(sc->label), "%s", label);
    sc->declared = true;
    sc->generation++;
    return true;
}

bool ns_scope_has_host(const ns_scope_t *sc, uint32_t ip)
{
    if (!sc->declared) {
        return false;
    }
    for (int i = 0; i < sc->n_nets; i++) {
        if ((ip & sc->nets[i].mask) == sc->nets[i].base) {
            return true;
        }
    }
    return false;
}

bool ns_scope_has_port(const ns_scope_t *sc, int port)
{
    if (!sc->declared) {
        return false;
    }
    for (int i = 0; i < sc->n_ports; i++) {
        if (sc->ports[i] == (uint16_t) port) {
            return true;
        }
    }
    return false;
}

int ns_scope_hosts(const ns_scope_t *sc, uint32_t *out, int max)
{
    if (!sc->declared) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < sc->n_nets; i++) {
        const ns_net_t *net = &sc->nets[i];
        uint32_t first = net->base, last = net->base | ~net->mask;
        /* /31 and /32 have no network or broadcast address to skip - the
         * same exception netscout's iter_hosts() makes, for the same reason:
         * a scope naming one host would otherwise enumerate nothing. */
        if (net->prefix < 31) {
            first += 1;
            last -= 1;
        }
        for (uint32_t ip = first; ; ip++) {
            if (n >= max) {
                return -1;
            }
            out[n++] = ip;
            if (ip == last) {
                break;
            }
        }
    }
    return n;
}

/* Append-or-refuse.
 *
 * `w += snprintf(out + w, n - w, ...)` is the idiom everybody writes and it is
 * wrong in exactly the case that matters here: once w has passed n, `n - w`
 * underflows to an enormous size_t and the next call writes past the end of
 * the buffer. These records are built from text that came off the wire, so
 * that case is reachable by somebody else's input. Every append goes through
 * this, and a buffer that has overflowed stays overflowed rather than
 * wrapping. */
typedef struct {
    char  *p;
    size_t n;
    size_t w;
    bool   ok;
} buf_t;

static void bufinit(buf_t *b, char *p, size_t n)
{
    b->p = p;
    b->n = n;
    b->w = 0;
    b->ok = n > 0;
    if (n) {
        p[0] = '\0';
    }
}

__attribute__((format(printf, 2, 3)))
static void bufadd(buf_t *b, const char *fmt, ...)
{
    if (!b->ok) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(b->p + b->w, b->n - b->w, fmt, ap);
    va_end(ap);
    if (r < 0 || (size_t) r >= b->n - b->w) {
        b->ok = false;
        return;
    }
    b->w += (size_t) r;
}

static int buflen(const buf_t *b)
{
    return b->ok ? (int) b->w : -1;
}

int ns_scope_json(const ns_scope_t *sc, char *out, size_t n)
{
    char ip[16];
    buf_t b;
    bufinit(&b, out, n);
    bufadd(&b, "{\"label\":\"%s\",\"networks\":[", sc->label);
    for (int i = 0; i < sc->n_nets; i++) {
        ns_ip_str(sc->nets[i].base, ip, sizeof(ip));
        bufadd(&b, "%s\"%s/%d\"", i ? "," : "", ip, sc->nets[i].prefix);
    }
    bufadd(&b, "],\"ports\":[");
    for (int i = 0; i < sc->n_ports; i++) {
        bufadd(&b, "%s%u", i ? "," : "", (unsigned) sc->ports[i]);
    }
    bufadd(&b, "]}");
    return buflen(&b);
}

/* Copies `in` into `out` with the two characters JSON cannot carry raw
 * escaped. A label comes off the wire, and an unescaped quote in it would
 * produce an audit line that does not parse - which is the one failure an
 * append-only record must not have, because nobody is watching when it
 * happens. */
static int json_str(char *out, size_t n, const char *in)
{
    size_t w = 0;
    for (; *in && w + 2 < n; in++) {
        if (*in == '"' || *in == '\\') {
            out[w++] = '\\';
            out[w++] = *in;
        } else if ((unsigned char) *in < 0x20) {
            if (w + 6 >= n) {
                break;
            }
            w += (size_t) snprintf(out + w, n - w, "\\u%04x", *in);
        } else {
            out[w++] = *in;
        }
    }
    if (w >= n) {
        return -1;
    }
    out[w] = '\0';
    return (int) w;
}

int ns_audit_json(char *out, size_t n, const ns_rec_t *r)
{
    char esc[224];
    buf_t b;
    bufinit(&b, out, n);
    bufadd(&b, "{\"ts_ms\":%llu,\"seq\":%u,\"run_id\":\"%s\","
           "\"actor\":\"%s\",\"action\":\"%s\"",
           (unsigned long long) r->ts_ms, (unsigned) r->seq,
           r->run_id ? r->run_id : "?",
           r->actor ? r->actor : "console",
           r->action ? r->action : "?");
    if (r->target) {
        json_str(esc, sizeof(esc), r->target);
        bufadd(&b, ",\"target\":\"%s\"", esc);
        /* A portless action says null rather than dropping the field. A reader
         * that has to guess which shape it is holding is a reader that will
         * guess wrong once. */
        if (r->port >= 0) {
            bufadd(&b, ",\"port\":%d", r->port);
        } else {
            bufadd(&b, ",\"port\":null");
        }
    }
    if (r->result) {
        bufadd(&b, ",\"result\":\"%s\"", r->result);
    }
    if (r->reason) {
        json_str(esc, sizeof(esc), r->reason);
        bufadd(&b, ",\"reason\":\"%s\"", esc);
    }
    if (r->extra) {
        bufadd(&b, "%s", r->extra);
    }
    bufadd(&b, "}");
    return buflen(&b);
}
