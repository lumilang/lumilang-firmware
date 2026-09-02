/* @req PLG-20
 * @req PLG-21
 * @req NET-2
 *
 * The scanner's refusals, driven through the capability it actually uses.
 *
 *     python3 plugin/host/harness.py test net-scan
 *
 * test_net_scan.c next door tests net_scan_scope.c - the parser and the
 * membership arithmetic - by calling it directly. This is the other half, and
 * it is the half that was untestable before the harness existed: net_scan.c
 * has no exported functions at all. Everything it does arrives as a line on
 * the control channel and leaves as a probe, a note or an audit record, so
 * the only way to test it is to be the control channel and the TCP stack.
 * That is what plugin/host/fakes/fake_cap_control.c and fake_cap_tcp.c are.
 *
 * The claim under test is NET-2's, and it is a claim about a *negative*: a
 * target outside the authorised scope is refused before any packet is sent.
 * Counting probes on a fake socket layer is the only way to check that, and
 * it is exactly the check that cannot be made from outside the device.
 */
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

static bool feed(const char *line)
{
    return fake_control_feed(line);
}

static void note_contains(const char *needle, const char *what)
{
    const char *n = fake_control_last_note();
    hp_check(n && strstr(n, needle), "%s (note was: %s)", what, n ? n : "(none)");
}

static void starting(void)
{
    /* Asked the only way the device can ask it. cap_control has no way to
     * enumerate what is registered - there is no such function in its header -
     * so "init() registered its verbs" is checked by putting the verbs in and
     * seeing them claimed. The double does not offer an enumeration either,
     * on purpose: a double wider than the capability lets a test be written
     * that the panel cannot pass.
     *
     * This is also the harness's real capability rather than a model of it.
     * plugin/host/fakes/fake_cap_control.c compiles cap_control.c unchanged,
     * so the prefix rule below is the panel's prefix rule. */
    hp_check(feed("SCOPE"), "SCOPE is claimed");
    hp_check(feed("DISCOVER"), "so is DISCOVER");
    hp_check(feed("PING 192.168.10.5"), "so is PING");
    hp_check(feed("PORTSCAN 192.168.10.5"), "so is PORTSCAN");

    hp_check(feed("NONSENSE") == false,
             "and nothing else is - a plugin that answered every line would "
             "silently take over the console");
    hp_check(feed("PINGER") == false,
             "including a longer word that merely starts with one of its "
             "verbs: the match ends at a space or the end of the line");
    hp_check(feed("SCOPES") == false, "and SCOPES is not SCOPE");
}

static void nothing_is_authorised_by_default(void)
{
    hp_eq_int(fake_tcp_probe_count(), 0, "no probe has been sent yet");

    feed("DISCOVER");
    note_contains("refused", "DISCOVER with no scope is refused");
    hp_eq_int(fake_tcp_probe_count(), 0,
              "and refused before any packet: there is no default scope and "
              "no wildcard, so an undeclared device scans nothing");

    feed("PING 192.168.10.5");
    hp_eq_int(fake_tcp_probe_count(), 0, "so is a ping");
    feed("PORTSCAN 192.168.10.5");
    hp_eq_int(fake_tcp_probe_count(), 0, "so is a port scan");
}

static void declaring(void)
{
    hp_check(feed("SCOPE SET acme-4471 192.168.10.0/28 80,443 dana"),
             "a well-formed scope is accepted");
    note_contains("scope acme-4471", "and the console says what was agreed");
    note_contains("1 net 2 port", "with what it authorised, counted");

    /* A bad redeclaration must not half-replace a good one. The scope in
     * force is an authorisation somebody gave; losing it to a typo would
     * either stop a scan that was agreed or, worse, widen one. */
    feed("SCOPE SET next 10.0.0.0/8 80");
    /* A /8 is refused - a scope is an authorisation, not a direction. Where
     * the refusal goes is worth pinning down, because it is not where the
     * others go: every refusal that reaches refuse() is written to the
     * console strip, and a rejected *declaration* is not. It goes to the
     * audit stream and to stdout, and the note left standing is still the
     * scope actually in force. That asymmetry is not obviously wrong - the
     * strip shows what is authorised, and nothing changed - but it was
     * invisible until something counted the notes. */
    hp_eq_str(fake_control_last_note(), "scope acme-4471  1 net 2 port",
              "a refused redeclaration leaves the console strip showing the "
              "scope that is still in force, rather than the one that was "
              "refused");
    feed("PING 192.168.10.5");
    hp_check(fake_tcp_probe_count() > 0,
             "and the scope that was already agreed is still the one that "
             "decides what may be probed");
}

static void outside_the_scope(void)
{
    int before = fake_tcp_probe_count();

    feed("PING 8.8.8.8");
    note_contains("refused", "somebody else's resolver is refused");
    hp_eq_int(fake_tcp_probe_count(), before,
              "and refused before any packet - this is NET-2's whole claim, "
              "and it is only checkable from inside");

    feed("PING 192.168.10.16");
    hp_eq_int(fake_tcp_probe_count(), before,
              "one address past the /28 is outside it");

    feed("PING example.com");
    hp_eq_int(fake_tcp_probe_count(), before,
              "a name is refused rather than resolved: a lookup is already a "
              "packet about an address nobody authorised");
}

static void inside_the_scope(void)
{
    fake_tcp_listen("192.168.10.5", 80);

    feed("PING 192.168.10.5 2");
    note_contains("ping 192.168.10.5  2/2",
                  "an authorised host answers on an authorised port");

    feed("PORTSCAN 192.168.10.5");
    note_contains("host 192.168.10.5  1 open",
                  "and a port scan reports only the ports the scope allows");

    /* 443 is authorised but nothing is listening. "closed" and "not allowed
     * to ask" are different answers and the plugin must not conflate them. */
    feed("PORTSCAN 192.168.10.6");
    note_contains("host 192.168.10.5  1 open",
                  "a host inside the scope that answers nothing produces no "
                  "'open' note at all, rather than an empty one");
}

static void a_sweep_it_will_not_do(void)
{
    hp_check(feed("SCOPE SET big 192.168.0.0/16 80"),
             "a /16 may be declared - membership is cheap");
    int before = fake_tcp_probe_count();
    feed("DISCOVER");
    note_contains("refused",
                  "but discovering across it is refused: NET-1 puts the heavy "
                  "sweep in the companion");
    hp_eq_int(fake_tcp_probe_count(), before,
              "and the refusal costs no packets");
}

static void clearing(void)
{
    feed("SCOPE CLEAR");
    int before = fake_tcp_probe_count();
    feed("DISCOVER");
    note_contains("refused", "after a clear, nothing is authorised again");
    hp_eq_int(fake_tcp_probe_count(), before, "and nothing is probed");
}

static void no_socket_is_left_open(void)
{
    hp_eq_int(fake_tcp_open_fds(), 0,
              "every connection this plugin opened, it closed");
}

int main(void)
{
    fake_reset_all();
    hp_boot();
    starting();
    nothing_is_authorised_by_default();
    declaring();
    outside_the_scope();
    inside_the_scope();
    a_sweep_it_will_not_do();
    clearing();
    no_socket_is_left_open();
    return hp_done("net-scan (plugin)");
}
