#pragma once
/*
 * The scope, and the audit record, with no network and no IDF in them.
 *
 * Everything in NET-2 that can be got wrong is here: parsing an authorisation,
 * deciding whether an address is inside it, refusing to enumerate a sweep this
 * device has no business attempting, and writing the line that says what was
 * done. None of that needs a socket, so none of it is compiled against one -
 * plugin/test/test_net_scan.c builds this file with cc on a host and checks
 * the refusals, which is the only way "refused before a packet is sent" is a
 * property rather than a claim in a comment.
 *
 * Fixed arrays, no allocation. A scanner that can fail to allocate while
 * deciding whether it is allowed to scan is a scanner that has to answer
 * "what happens then", and the answer nobody wants is "it scans".
 */
/* @req NET-2 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NS_MAX_NETS   4
#define NS_MAX_PORTS  16

/* What one device may enumerate. NET-1 is explicit that an ESP32 is too thin
 * for a /24 sweep and that the heavy scanning belongs to the companion, so the
 * limit is stated as a number here rather than discovered as a watchdog reset
 * in the field. A scope may still *contain* a wider network - membership is
 * cheap - but DISCOVER refuses to walk more than this and says so. */
#define NS_MAX_SWEEP  64

typedef struct {
    uint32_t base;      /* host order, already masked */
    uint32_t mask;
    int      prefix;
} ns_net_t;

typedef struct {
    char     label[48];
    ns_net_t nets[NS_MAX_NETS];
    int      n_nets;
    uint16_t ports[NS_MAX_PORTS];
    int      n_ports;
    bool     declared;      /* false is "no scope", and no default exists */
    uint32_t generation;    /* bumped on every declaration; part of run_id */
} ns_scope_t;

/* "10.0.0.7" -> host-order integer. Strict: four decimal octets, nothing else,
 * no leading-zero octal reading, no trailing text. */
bool ns_parse_ipv4(const char *s, uint32_t *out);

void ns_ip_str(uint32_t ip, char *out, size_t n);

/* Declare a scope. `nets` is "a.b.c.d[/p],..." and `ports` is "80,443,8000-8010"
 * or "" for "no TCP port is authorised". Returns false and fills `err` with a
 * sentence a person can act on. An empty network list is refused: there is no
 * wildcard and no default. */
bool ns_scope_parse(ns_scope_t *sc, const char *label, const char *nets,
                    const char *ports, char *err, size_t errn);

bool ns_scope_has_host(const ns_scope_t *sc, uint32_t ip);
bool ns_scope_has_port(const ns_scope_t *sc, int port);

/* The addresses this scope authorises, or -1 if there are more than `max`
 * (see NS_MAX_SWEEP). Network and broadcast addresses of a sized network are
 * skipped, as netscout's iter_hosts() does. */
int ns_scope_hosts(const ns_scope_t *sc, uint32_t *out, int max);

/* Renders the scope as the JSON object netscout's audit records carry, so a
 * device record and a companion record describe an authorisation the same way.
 * Returns the length written, or -1 if it did not fit. */
int ns_scope_json(const ns_scope_t *sc, char *out, size_t n);

/* One audit line. Every field is either supplied or omitted; nothing is
 * invented. `ts_ms` is milliseconds since boot rather than a wall clock,
 * because this device has no clock it can vouch for - see the note in
 * net_scan.c about what that costs a reader. */
typedef struct {
    const char *action;     /* "scope.declared", "scope.refused", "ping", ... */
    const char *run_id;
    const char *actor;
    uint64_t    ts_ms;
    uint32_t    seq;
    const char *target;     /* NULL to omit */
    int         port;       /* <0 to emit null */
    const char *result;
    const char *reason;     /* NULL to omit */
    const char *extra;      /* raw JSON fragment, ",\"k\":v", or NULL */
} ns_rec_t;

int ns_audit_json(char *out, size_t n, const ns_rec_t *r);
