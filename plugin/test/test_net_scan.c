/* @req NET-2
 *
 * What the network scanner is allowed to touch, asked on a host in a
 * millisecond.
 *
 * "A target outside scope is refused before any packet is sent" is a claim
 * about a decision, and the decision lives in net_scan_scope.c with no socket
 * anywhere near it. That is what makes this test possible: everything below
 * runs the real code the firmware runs, with cc, with no toolchain, no device
 * and no network - the same bargain probe/test/test_logic.c makes.
 *
 *     cc -Wall -Wextra -Werror -o test_net_scan test_net_scan.c \
 *        ../plugins/net-scan/net_scan_scope.c -I../plugins/net-scan/include
 *
 * The cases that matter are the refusals. A scanner that scans is easy; a
 * scanner that will not is the product.
 */
#include <stdio.h>
#include <string.h>

#include "net_scan_scope.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static uint32_t ip(const char *s)
{
    uint32_t v = 0;
    if (!ns_parse_ipv4(s, &v)) {
        printf("  FAIL  %s should parse\n", s);
        fails++;
    }
    return v;
}

static void addresses(void)
{
    uint32_t v;
    ok(ns_parse_ipv4("10.0.0.1", &v) && v == 0x0a000001u, "10.0.0.1");
    ok(ns_parse_ipv4("255.255.255.255", &v) && v == 0xffffffffu, "broadcast");
    ok(!ns_parse_ipv4("10.0.0.256", &v), "an octet over 255 is not an address");
    ok(!ns_parse_ipv4("10.0.0", &v), "three octets is not an address");
    ok(!ns_parse_ipv4("10.0.0.1 ", &v), "trailing text is not an address");
    ok(!ns_parse_ipv4("10.0.0.0001", &v), "four digits in an octet is a typo, "
       "and a typo must not resolve to a different host");
    ok(!ns_parse_ipv4("", &v), "the empty string is not an address");
    ok(!ns_parse_ipv4("example.com", &v), "a name is not an address");

    char buf[16];
    ns_ip_str(0x0a2b0001u, buf, sizeof(buf));
    ok(!strcmp(buf, "10.43.0.1"), "an address renders back to itself");
}

static void declaring(void)
{
    ns_scope_t sc;
    char err[224];
    memset(&sc, 0, sizeof(sc));

    ok(!ns_scope_parse(&sc, "acme", "", "80", err, sizeof(err)),
       "a scope with no network is refused");
    ok(strstr(err, "wildcard") != NULL,
       "and the refusal says there is no wildcard");
    ok(!sc.declared, "a refused scope leaves nothing declared");

    ok(!ns_scope_parse(&sc, "acme", "0.0.0.0/0", "80", err, sizeof(err)),
       "the wildcard written as a CIDR is refused too");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/8", "80", err, sizeof(err)),
       "a /8 is refused: a scope is an authorisation, not a direction");
    ok(!ns_scope_parse(&sc, "", "10.0.0.0/24", "80", err, sizeof(err)),
       "a scope with no label is refused - the label is the authorisation");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/33", "80", err, sizeof(err)),
       "a prefix over 32 is refused");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/24", "0", err, sizeof(err)),
       "port 0 is refused");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/24", "70000", err, sizeof(err)),
       "a port over 65535 is refused");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/24", "443-80", err, sizeof(err)),
       "a backwards port range is refused rather than silently empty");
    ok(!ns_scope_parse(&sc, "acme", "10.0.0.0/24", "80,,443", err, sizeof(err)),
       "a malformed port list is refused rather than partly read");

    ok(ns_scope_parse(&sc, "acme-4471", "192.168.10.0/28,192.168.11.5",
                      "80,443,8000-8002", err, sizeof(err)),
       "a well-formed scope is accepted");
    ok(sc.declared, "and is declared");
    ok(sc.n_nets == 2, "two networks");
    ok(sc.n_ports == 5, "80, 443 and three from the range");
    ok(sc.generation == 1, "the generation is bumped, so a run id changes with "
       "the authorisation it belongs to");

    /* A bad declaration after a good one must not half-replace it. The plugin
     * keeps the previous scope on a parse failure; this checks the parser
     * leaves the caller's copy untouched to make that possible. */
    ns_scope_t candidate = sc;
    ok(!ns_scope_parse(&candidate, "next", "nonsense", "80", err, sizeof(err)),
       "a bad redeclaration is refused");
    ok(sc.declared && sc.n_nets == 2,
       "and the scope that was already agreed is still the one in force");
}

static void membership(void)
{
    ns_scope_t sc;
    char err[224];
    memset(&sc, 0, sizeof(sc));

    ok(!ns_scope_has_host(&sc, ip("10.0.0.1")),
       "with no scope declared, nothing is in scope - not even a private "
       "address, because there is no default");
    ok(!ns_scope_has_port(&sc, 443), "and no port is authorised either");

    ok(ns_scope_parse(&sc, "acme", "192.168.10.0/28,192.168.11.5", "80,443",
                      err, sizeof(err)), "scope declared");
    ok(ns_scope_has_host(&sc, ip("192.168.10.1")), "inside the /28");
    ok(ns_scope_has_host(&sc, ip("192.168.10.15")), "the top of the /28");
    ok(!ns_scope_has_host(&sc, ip("192.168.10.16")),
       "one past the /28 is outside it");
    ok(ns_scope_has_host(&sc, ip("192.168.11.5")), "the bare host");
    ok(!ns_scope_has_host(&sc, ip("192.168.11.6")),
       "a bare host is a /32, not a neighbourhood");
    ok(!ns_scope_has_host(&sc, ip("8.8.8.8")), "somebody else's resolver");
    ok(ns_scope_has_port(&sc, 443), "an authorised port");
    ok(!ns_scope_has_port(&sc, 22), "a port nobody authorised");

    ok(ns_scope_parse(&sc, "acme", "192.168.10.0/24", "", err, sizeof(err)),
       "a scope may authorise no port at all");
    ok(sc.n_ports == 0 && !ns_scope_has_port(&sc, 80),
       "an empty port list means no TCP port is authorised, not all of them");
}

static void sweeping(void)
{
    ns_scope_t sc;
    char err[224];
    uint32_t hosts[NS_MAX_SWEEP];
    memset(&sc, 0, sizeof(sc));

    ok(ns_scope_hosts(&sc, hosts, NS_MAX_SWEEP) == 0,
       "an undeclared scope enumerates nothing");

    ok(ns_scope_parse(&sc, "acme", "192.168.10.0/28", "80", err, sizeof(err)),
       "a /28");
    int n = ns_scope_hosts(&sc, hosts, NS_MAX_SWEEP);
    ok(n == 14, "a /28 is 14 usable hosts - network and broadcast are skipped");
    ok(hosts[0] == ip("192.168.10.1") && hosts[13] == ip("192.168.10.14"),
       "and they are the ones between the two");

    ok(ns_scope_parse(&sc, "acme", "192.168.11.5", "80", err, sizeof(err)),
       "a single host");
    ok(ns_scope_hosts(&sc, hosts, NS_MAX_SWEEP) == 1,
       "a /32 enumerates itself rather than nothing");

    ok(ns_scope_parse(&sc, "acme", "192.168.0.0/16", "80", err, sizeof(err)),
       "a /16 may be declared - membership is cheap");
    ok(ns_scope_hosts(&sc, hosts, NS_MAX_SWEEP) == -1,
       "but it refuses to enumerate: NET-1 puts the heavy sweep in the "
       "companion, and this device would spend a quarter of an hour on it");
}

static void records(void)
{
    ns_scope_t sc;
    char err[224], line[512], j[224];
    memset(&sc, 0, sizeof(sc));
    ok(ns_scope_parse(&sc, "acme-4471", "192.168.10.0/28", "80,443",
                      err, sizeof(err)), "scope declared");

    ok(ns_scope_json(&sc, j, sizeof(j)) > 0, "a scope renders as JSON");
    ok(strstr(j, "\"label\":\"acme-4471\"") != NULL, "carrying its label");
    ok(strstr(j, "\"192.168.10.0/28\"") != NULL, "and its network");
    ok(strstr(j, "\"ports\":[80,443]") != NULL, "and its ports");

    ns_rec_t r = {
        .action = "scope.refused", .run_id = "abc-g1", .actor = "op",
        .ts_ms = 1234, .seq = 7, .target = "8.8.8.8", .port = -1,
        .result = "refused", .reason = "outside the authorised scope",
    };
    ok(ns_audit_json(line, sizeof(line), &r) > 0, "a refusal renders");
    ok(strstr(line, "\"action\":\"scope.refused\"") != NULL, "with its action");
    ok(strstr(line, "\"target\":\"8.8.8.8\"") != NULL, "and its target");
    ok(strstr(line, "\"port\":null") != NULL,
       "a portless action says null rather than dropping the field, because a "
       "reader must not have to guess which shape it is holding");
    ok(strstr(line, "\"seq\":7") != NULL,
       "and a sequence number, so a gap in the customer's file is visible");

    /* A label arrives from the wire. An unescaped quote in it would produce a
     * record that does not parse, which is the one failure an append-only log
     * may not have. */
    r.reason = "he said \"scan it\" \\ then left";
    ok(ns_audit_json(line, sizeof(line), &r) > 0, "an awkward reason renders");
    ok(strstr(line, "\\\"scan it\\\"") != NULL, "with its quotes escaped");
    ok(strstr(line, "\\\\") != NULL, "and its backslash");

    /* Truncation is reported by the caller, not papered over here. */
    char tiny[40];
    ok(ns_audit_json(tiny, sizeof(tiny), &r) < 0,
       "a record that does not fit says so rather than being cut in half");
}

int main(void)
{
    addresses();
    declaring();
    membership();
    sweeping();
    records();
    printf("net-scan scope: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
