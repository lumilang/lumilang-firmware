/*
 * Scanning the network this device is standing on, inside an authorisation
 * somebody wrote down.
 *
 * NET-1 asks for discover / ping / portscan, and says plainly where they run:
 * the heavy sweeping is netscout's job on a laptop, and the device's role is
 * being *inside* the customer's network. So this is the small end of that
 * split - a bounded sweep, from the vantage point that is already there, with
 * the same JSON shapes netscout emits so one reader parses both.
 *
 * Three things about this file are not decoration.
 *
 * There is no default scope and no wildcard. Every verb below refuses before
 * it opens a socket if no authorisation has been declared, and refuses a
 * target outside the one that has - and the refusal is written to the audit
 * stream, because a refusal nobody can see is indistinguishable from a scan
 * nobody logged. NET-2 is the whole reason this plugin is allowed to exist.
 *
 * The audit stream is the console, not a file. This device has no partition
 * it can promise to keep and no clock it can vouch for, so records carry
 * milliseconds since boot and a per-boot run id rather than a wall time that
 * would look authoritative and be wrong. They are appended to a stream and
 * never rewritten, which is the property NET-2 asks for; the file that gets
 * handed to a customer is the companion's netscout-audit.jsonl, written by
 * whoever is reading this channel. The sequence number is there so a gap in
 * that file is visible rather than silent.
 *
 * And what bounds this is the scope, not the runtime. Under PLG-1 a plugin is
 * linked into the image, so this code has the whole address space and every
 * capability the set carries - BIZ-10 says so in as many words. Nothing here
 * is sandboxed. The scope check is a rule this file follows, of the kind an
 * auditor can read and a test can exercise, and it is worth exactly what the
 * build-time admission of the source is worth (PLG-8). Do not read the word
 * "refused" below as an enforcement boundary; read it as this plugin keeping
 * the promise its manifest makes.
 */
/* @req NET-1 */
/* @req NET-2 */
/* @req NET-3 */
/* @req BIZ-10 */
#include "plug.h"
#include "cap_control.h"
#include "cap_tcp.h"
#include "net_scan_scope.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "esp_random.h"
#include "esp_timer.h"

/* How long one probe waits. Short, because the number of probes is the number
 * of hosts times the number of ports and a scope of 64 hosts times 8 ports is
 * 512 of them: at two seconds each that is a quarter of an hour, which is not
 * a scan anybody waits for. A closed port answers immediately with a reset; a
 * filtered one is what this timeout is actually measuring, and a firewall
 * block is the correct outcome rather than something to route around. */
#define PROBE_MS      400
#define PING_DEFAULT  3

static ns_scope_t s_scope;
static char s_run[24];
static char s_actor[40] = "unnamed-operator";
static uint32_t s_seq;

/* ------------------------------------------------------------------ audit */

static uint64_t now_ms(void)
{
    return (uint64_t) (esp_timer_get_time() / 1000);
}

static void audit(const char *action, const char *target, int port,
                  const char *result, const char *reason, const char *extra)
{
    char line[512];
    ns_rec_t r = {
        .action = action, .run_id = s_run, .actor = s_actor,
        .ts_ms = now_ms(), .seq = ++s_seq, .target = target, .port = port,
        .result = result, .reason = reason, .extra = extra,
    };
    if (ns_audit_json(line, sizeof(line), &r) < 0) {
        /* A record that did not fit is itself a record. Losing it silently is
         * the one thing an append-only log may not do. */
        printf("@@AUDIT {\"ts_ms\":%llu,\"seq\":%u,\"action\":\"audit.truncated\","
               "\"of\":\"%s\"}\n", (unsigned long long) r.ts_ms,
               (unsigned) r.seq, action);
        return;
    }
    printf("@@AUDIT %s\n", line);
}

/* The one place a refusal is written. Every caller below goes through it, so
 * "logged" is not something each verb has to remember to do. */
static void refuse(const char *action, const char *target, int port,
                   const char *reason)
{
    audit("scope.refused", target, port, "refused", reason, NULL);
    cap_control_note("refused %s %s", action, target ? target : "");
    printf("@@ERR %s refused: %s\n", action, reason);
}

/* Is there an authorisation at all? Asked before anything else, by every verb,
 * because "no scope" is a different answer from "outside scope" and the
 * operator needs to be told which. */
static bool authorised(const char *action)
{
    if (s_scope.declared) {
        return true;
    }
    refuse(action, NULL, -1,
           "no scope has been declared. Declare one with "
           "SCOPE SET <label> <networks> <ports> - there is no default and no "
           "wildcard, so nothing is scanned until somebody says what may be.");
    return false;
}

/* Resolves a target the operator named, and checks it before any packet. Note
 * the order: parse, then scope, then socket. A name that had to be resolved
 * first would already have sent a DNS query about an address we are not
 * allowed to touch. */
static bool target_ok(const char *action, const char *host, int port,
                      uint32_t *ip)
{
    if (!authorised(action)) {
        return false;
    }
    if (!ns_parse_ipv4(host, ip)) {
        refuse(action, host, port,
               "targets are given as IPv4 addresses. A name would have to be "
               "resolved before it could be checked against the scope, which "
               "is a packet sent about an address nobody authorised.");
        return false;
    }
    if (!ns_scope_has_host(&s_scope, *ip)) {
        char why[224];
        snprintf(why, sizeof(why), "%s is outside the authorised scope '%s'; "
                 "refusing to probe it", host, s_scope.label);
        refuse(action, host, port, why);
        return false;
    }
    if (port >= 0 && !ns_scope_has_port(&s_scope, port)) {
        char why[224];
        snprintf(why, sizeof(why), "port %d on %s is outside the authorised "
                 "port set; refusing to connect", port, host);
        refuse(action, host, port, why);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ verbs */

static void v_scope_report(void)
{
    char j[224];
    if (!s_scope.declared) {
        printf("@@SCOPE {\"declared\":false,\"note\":\"no scope. Nothing is "
               "scanned until one is declared.\"}\n");
        return;
    }
    if (ns_scope_json(&s_scope, j, sizeof(j)) < 0) {
        printf("@@ERR SCOPE does not fit a line\n");
        return;
    }
    printf("@@SCOPE {\"declared\":true,\"actor\":\"%s\",\"run_id\":\"%s\","
           "\"scope\":%s}\n", s_actor, s_run, j);
}

static void v_scope_set(char *args)
{
    /* label networks ports [operator]. Four tokens, split by hand rather than
     * with sscanf: a width on %s truncates instead of failing, and a truncated
     * network list is a scope that authorises something narrower than what was
     * agreed - or wider, if the truncation lands on a prefix. */
    char *tok[4] = {NULL, NULL, NULL, NULL};
    int n = 0;
    char *p = args;
    while (*p && n < 4) {
        while (*p == ' ') {
            p++;
        }
        if (!*p) {
            break;
        }
        tok[n++] = p;
        while (*p && *p != ' ') {
            p++;
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    if (n < 2) {
        printf("@@ERR SCOPE SET <label> <networks> [ports] [operator] - "
               "networks is a.b.c.d or a.b.c.d/p, comma separated; ports is "
               "80,443,8000-8010 or - for none\n");
        return;
    }
    char err[224];
    ns_scope_t candidate = s_scope;
    if (!ns_scope_parse(&candidate, tok[0], tok[1], n > 2 ? tok[2] : "",
                        err, sizeof(err))) {
        /* The old scope survives a bad declaration. Replacing it with nothing
         * would be safe; replacing it with half of what was typed would not,
         * and "the parse failed so the previous authorisation still stands" is
         * the only state a person can reason about. */
        audit("scope.rejected", NULL, -1, "refused", err, NULL);
        printf("@@ERR SCOPE %s\n", err);
        return;
    }
    s_scope = candidate;
    if (n > 3) {
        snprintf(s_actor, sizeof(s_actor), "%s", tok[3]);
    }
    snprintf(s_run, sizeof(s_run), "%08x-g%u",
             (unsigned) (esp_random() & 0xffffffffu),
             (unsigned) s_scope.generation);

    char j[224], extra[320];
    ns_scope_json(&s_scope, j, sizeof(j));
    snprintf(extra, sizeof(extra), ",\"scope\":%s", j);
    audit("scope.declared", NULL, -1, "declared", NULL, extra);
    cap_control_note("scope %s  %d net %d port", s_scope.label,
                     s_scope.n_nets, s_scope.n_ports);
    v_scope_report();
}

static void v_scope_clear(void)
{
    if (s_scope.declared) {
        audit("scope.cleared", NULL, -1, "cleared", NULL, NULL);
    }
    uint32_t gen = s_scope.generation;
    memset(&s_scope, 0, sizeof(s_scope));
    s_scope.generation = gen;
    cap_control_note("scope cleared");
    v_scope_report();
}

/* One host, every authorised port. Returns how many answered. */
static int scan_host(uint32_t ip, const char *action)
{
    char host[16], extra[288];
    ns_ip_str(ip, host, sizeof(host));
    int open_n = 0, w = 0;
    char open[128];
    open[0] = '\0';

    for (int i = 0; i < s_scope.n_ports; i++) {
        int port = s_scope.ports[i];
        int ms = cap_tcp_probe(host, port, PROBE_MS);
        if (ms < 0) {
            continue;
        }
        w += snprintf(open + w, sizeof(open) - (size_t) w, "%s%d",
                      open_n ? "," : "", port);
        open_n++;
        if ((size_t) w >= sizeof(open)) {
            break;
        }
        audit(action, host, port, "open", NULL, NULL);
    }
    snprintf(extra, sizeof(extra), ",\"open_ports\":[%s],\"scope_label\":\"%s\"",
             open, s_scope.label);
    audit(open_n ? "discover.host" : "discover.miss", host, -1,
          open_n ? "alive" : "no-answer", NULL, extra);
    if (open_n) {
        cap_control_note("host %s  %d open", host, open_n);
        printf("@@HOST {\"target\":\"%s\",\"open_ports\":[%s]}\n", host, open);
    }
    return open_n;
}

static void v_discover(void)
{
    if (!authorised("DISCOVER")) {
        return;
    }
    if (s_scope.n_ports == 0) {
        refuse("DISCOVER", NULL, -1,
               "the scope authorises no TCP port, so there is nothing this "
               "device may connect to. Discovery here is a connect probe - "
               "there is no raw socket and no ICMP.");
        return;
    }
    uint32_t hosts[NS_MAX_SWEEP];
    int n = ns_scope_hosts(&s_scope, hosts, NS_MAX_SWEEP);
    if (n < 0) {
        char why[224];
        snprintf(why, sizeof(why),
                 "this scope expands to more than %d addresses. NET-1 puts the "
                 "heavy sweeping in the companion for exactly this reason - "
                 "narrow the scope, or run netscout from the laptop.",
                 NS_MAX_SWEEP);
        refuse("DISCOVER", NULL, -1, why);
        return;
    }
    audit("discover.begin", NULL, -1, "started", NULL, NULL);
    cap_control_note("discover %d host %d port", n, s_scope.n_ports);
    printf("@@DISCOVER {\"hosts\":%d,\"ports\":%d,\"scope\":\"%s\"}\n",
           n, s_scope.n_ports, s_scope.label);

    int alive = 0;
    for (int i = 0; i < n; i++) {
        alive += scan_host(hosts[i], "discover.port") > 0 ? 1 : 0;
    }
    char extra[96];
    snprintf(extra, sizeof(extra), ",\"scanned\":%d,\"alive\":%d", n, alive);
    audit("discover.done", NULL, -1, "complete", NULL, extra);
    printf("@@DISCOVERED {\"scanned\":%d,\"alive\":%d}\n", n, alive);
}

static void v_ping(const char *host, int count)
{
    uint32_t ip;
    if (!target_ok("PING", host, -1, &ip)) {
        return;
    }
    if (s_scope.n_ports == 0) {
        refuse("PING", host, -1,
               "the scope authorises no TCP port. A connect probe is the only "
               "reachability test this device has; there is no ICMP here.");
        return;
    }
    int port = s_scope.ports[0];
    int sent = 0, got = 0, total = 0, best = -1, worst = -1;
    for (int i = 0; i < count; i++) {
        sent++;
        int ms = cap_tcp_probe(host, port, PROBE_MS);
        if (ms < 0) {
            continue;
        }
        got++;
        total += ms;
        if (best < 0 || ms < best) {
            best = ms;
        }
        if (ms > worst) {
            worst = ms;
        }
    }
    char extra[288];
    snprintf(extra, sizeof(extra),
             ",\"method\":\"tcp-connect/%d\",\"sent\":%d,\"received\":%d,"
             "\"rtt_avg_ms\":%d,\"rtt_min_ms\":%d,\"rtt_max_ms\":%d,"
             "\"scope_label\":\"%s\"",
             port, sent, got, got ? total / got : -1, best, worst,
             s_scope.label);
    audit("ping", host, port, got ? "alive" : "no-answer", NULL, extra);
    cap_control_note("ping %s  %d/%d", host, got, sent);
    printf("@@PING {\"target\":\"%s\",\"port\":%d,\"sent\":%d,\"received\":%d,"
           "\"rtt_avg_ms\":%d}\n", host, port, sent, got,
           got ? total / got : -1);
}

static void v_portscan(const char *host)
{
    uint32_t ip;
    if (!target_ok("PORTSCAN", host, -1, &ip)) {
        return;
    }
    if (s_scope.n_ports == 0) {
        refuse("PORTSCAN", host, -1,
               "the scope authorises no TCP port. There is no port range to "
               "fall back on: an unstated port is an unauthorised one.");
        return;
    }
    audit("portscan.begin", host, -1, "started", NULL, NULL);
    scan_host(ip, "portscan.port");
}

/* --------------------------------------------------------------- dispatch */

static bool handle(const char *line)
{
    static char args[256];
    char host[64];
    int count;

    if (!strcmp(line, "SCOPE")) {
        v_scope_report();
    } else if (!strncmp(line, "SCOPE SET ", 10)) {
        snprintf(args, sizeof(args), "%s", line + 10);
        v_scope_set(args);
    } else if (!strcmp(line, "SCOPE CLEAR")) {
        v_scope_clear();
    } else if (!strcmp(line, "DISCOVER")) {
        v_discover();
    } else if (sscanf(line, "PING %63s %d", host, &count) == 2) {
        v_ping(host, count > 0 && count <= 10 ? count : PING_DEFAULT);
    } else if (sscanf(line, "PING %63s", host) == 1) {
        v_ping(host, PING_DEFAULT);
    } else if (sscanf(line, "PORTSCAN %63s", host) == 1) {
        v_portscan(host);
    } else if (!strncmp(line, "SCOPE", 5) || !strncmp(line, "PING", 4)
               || !strncmp(line, "PORTSCAN", 8)) {
        printf("@@ERR net-scan: SCOPE | SCOPE SET <label> <nets> [ports] "
               "[operator] | SCOPE CLEAR | DISCOVER | PING <ip> [n] | "
               "PORTSCAN <ip>\n");
    } else {
        return false;
    }
    return true;
}

static const char *const VERBS[] = { "SCOPE", "DISCOVER", "PING", "PORTSCAN" };

static esp_err_t init(void)
{
    /* No scope, no run id, nothing authorised. The state this starts in is the
     * state NET-2 requires it to start in, and it is worth being able to point
     * at the two lines that make it so. */
    memset(&s_scope, 0, sizeof(s_scope));
    snprintf(s_run, sizeof(s_run), "%08x-g0",
             (unsigned) (esp_random() & 0xffffffffu));

    for (size_t i = 0; i < sizeof(VERBS) / sizeof(VERBS[0]); i++) {
        if (!cap_control_register(VERBS[i], handle)) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (cap_tcp_up() != ESP_OK) {
        /* Not fatal: a device with no link yet still has to be able to accept
         * a scope and refuse things. The first probe brings the stack up. */
        printf("@@SCAN {\"link\":false}\n");
    }
    printf("@@SCAN {\"verbs\":%u,\"scope\":false,\"max_sweep\":%d,"
           "\"run_id\":\"%s\"}\n",
           (unsigned) (sizeof(VERBS) / sizeof(VERBS[0])), NS_MAX_SWEEP, s_run);
    return ESP_OK;
}

/* No view. What this plugin shows is lines on the console strip the core owns,
 * which is the arrangement NET-3 asks for: an app that could replace the
 * console could remove it, and a device scanning somebody's network is exactly
 * the case where that must not be possible. */
const plug_api_t net_scan_api = {
    .init = init,
};
