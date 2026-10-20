/* @req PLG-21
 * @req NET-5 */
#include "cap_contract.h"

#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_https.h"
#include "cap_ssdp.h"
#include "cap_store.h"
#include "cap_tcp.h"
#include "cap_time.h"
#include "cap_tls.h"
#include "cap_wasm.h"

/* CAP_CONTRACT_HOST is defined by plugin/host/harness.py and by nothing else.
 * The cases it guards reach into plugin/host/fakes to arrange a world - a
 * response of an exactly chosen size, a store with no application behind it -
 * and those symbols do not exist in a firmware, so this is a compile-time
 * split rather than a runtime one. */
#ifdef CAP_CONTRACT_HOST
#include "fakes.h"
#endif

static cap_contract_report_t s_report;
static int s_fails, s_skipped;

static void check(const char *cap, const char *what, bool ok)
{
    if (!ok) {
        s_fails++;
    }
    if (s_report) {
        s_report(ok, cap, what);
    }
}

/* ------------------------------------------------------------------ tcp */

static void contract_tcp(void)
{
    /* Stable while nothing changed. A plugin that calls it on every request -
     * and net-scan does, through probe - must not get a different answer the
     * second time for no reason.
     *
     * Which is a weaker claim than the one this used to make. "Idempotent" was
     * read as "latching", and latching is what the capability actually did: it
     * cached the first ESP_OK and answered it for the rest of the boot, on a
     * board that had never associated. Same answer to the same conditions is
     * the contract; same answer forever is the bug. */
    esp_err_t a = cap_tcp_up();
    esp_err_t b = cap_tcp_up();
    check("tcp", "cap_tcp_up gives the same answer twice running", a == b);

#ifdef CAP_CONTRACT_HOST
    /* And the other half of it, which needs a link somebody can take away.
     * On the device there is no way to unplug the network from inside a test;
     * on the host the double can, and this is the case that fails against a
     * capability that remembers its yes. */
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    check("tcp", "a link that goes away is reported, not remembered",
          cap_tcp_up() == ESP_ERR_INVALID_STATE);
    fake_tcp_set_up(ESP_OK);
    check("tcp", "and a link that comes back is noticed",
          cap_tcp_up() == ESP_OK);
#else
    s_skipped += 2;
#endif

    /* Every failure is -1 and they are not told apart. TEST-NET-1 is
     * reserved by RFC 5737 and answers nowhere, on any machine. */
    check("tcp", "a probe of an address that answers nowhere is -1",
          cap_tcp_probe("192.0.2.1", 9, 50) == -1);
    check("tcp", "a connect to it is -1 as well",
          cap_tcp_connect("192.0.2.1", 9, 50) == -1);
    check("tcp", "a name that does not resolve is -1, not a crash",
          cap_tcp_connect("no-such-host.invalid", 80, 50) == -1);

    /* Resolution, separately from connecting, because the two failures are
     * different: this must answer with an address or say the name is not
     * there, and it must not write into a buffer too small to hold one. */
    char addr[20] = "xx";
    /* Two answers are correct here, and cap_tcp.h says so: ESP_ERR_NOT_FOUND
     * when the name does not resolve, "or whatever cap_tcp_up() said if there
     * is no link to resolve over". This asserted only the first, which is why
     * it passed against the double - whose link is up by default - and failed
     * on the first device that ever ran it: under QEMU there is no link at all
     * (`cap.tcp: net link=none addr=0.0.0.0`), so tcp_posix.c:54-57 returns
     * the link's own code, exactly as documented.
     *
     * The link selects between them rather than either being accepted: a
     * capability that flattened a link fault into ESP_ERR_NOT_FOUND would pass
     * an "either" assertion, and that flattening is what the https case below
     * devotes a paragraph to catching. The cost is that cap_tcp_up() is read
     * here and again inside cap_tcp_resolve(), so a board that associates
     * between the two would fail a capability that behaved correctly. Neither
     * tier can produce that - QEMU never has a link, and the double's link
     * only changes when a case changes it - so it is recorded rather than
     * designed around. */
    esp_err_t link = cap_tcp_up();
    esp_err_t resolved = cap_tcp_resolve("no-such-host.invalid", addr,
                                         sizeof(addr));
    check("tcp", "a name that does not resolve is ESP_ERR_NOT_FOUND, or the "
                 "link's own code when there is no link to resolve over",
          link == ESP_OK ? resolved == ESP_ERR_NOT_FOUND : resolved == link);
    check("tcp", "and nothing is left in the caller's buffer to mistake for one",
          addr[0] == '\0');
    check("tcp", "a buffer too small for an address is refused, not filled",
          cap_tcp_resolve("localhost", addr, 4) == ESP_ERR_INVALID_ARG);

    /* The one call that is allowed to be handed rubbish. */
    cap_tcp_close(-1);
    check("tcp", "closing -1 is ignored rather than fatal", true);
}

/* ----------------------------------------------------------------- https */

static char s_buf[256];

#ifdef CAP_CONTRACT_HOST
static bool contract_collect(const void *data, size_t length, void *context)
{
    struct { unsigned char *bytes; size_t *total; int *pieces; } *state = context;
    if (*state->total + length <= 6000) {
        memcpy(state->bytes + *state->total, data, length);
    }
    *state->total += length;
    (*state->pieces)++;
    return true;
}
#endif

static void contract_https(void)
{
    /* A URL nothing serves is an error, and never ESP_OK with a stale buffer.
     * Runs anywhere: on the device there is no such host either. */
    memset(s_buf, 'A', sizeof(s_buf));
    size_t got = 12345;
    esp_err_t err = cap_https_get("http://no-such-host.invalid/x", s_buf,
                                  sizeof(s_buf), &got);
    check("https", "a request that cannot be made is not ESP_OK", err != ESP_OK);

    /* NET-5's any-method entry refuses a malformed request before a packet is sent, so these run on the device too. */
    const unsigned char one_byte[] = "x";
    const cap_https_header_t owned[] = { { "Host", "elsewhere" } };
    cap_https_request_t unknown_method = { "PATCH", "http://h/x", NULL, 0, NULL, 0 };
    cap_https_request_t body_on_get = { "GET", "http://h/x", NULL, 0, one_byte, 1 };
    cap_https_request_t client_header = { "GET", "http://h/x", owned, 1, NULL, 0 };
    cap_https_reply_t reply = { .status = 99, .length = 5, .content_type = "stale" };
    check("https", "a method outside GET, POST, PUT, DELETE and HEAD is refused",
          cap_https_request_stream(&unknown_method, &reply, NULL, NULL) == ESP_ERR_INVALID_ARG);
    check("https", "and the reply is cleared, not left from an earlier call",
          reply.status == 0 && reply.length == -1 && reply.content_type[0] == '\0');
    check("https", "a body on GET is refused", cap_https_request_stream(&body_on_get, &reply, NULL, NULL) == ESP_ERR_INVALID_ARG);
    check("https", "a header the client owns is refused", cap_https_request_stream(&client_header, &reply, NULL, NULL) == ESP_ERR_INVALID_ARG);

#ifndef CAP_CONTRACT_HOST
    s_skipped += 7;   /* the seven https cases below */
    s_skipped += 6;   /* and the six request-stream cases after them */
#else
    /* The refusal this capability exists for, pinned at the exact boundary.
     * `cap` includes the terminator, so a body of cap-1 is the largest that
     * fits and a body of cap is refused - refused, not truncated, because a
     * truncated document parses to nonsense and nobody notices for a week. */
    fake_https_reset();
    fake_tcp_set_up(ESP_OK);
    fake_https_reply_of_size("/fits", 63);
    fake_https_reply_of_size("/exact", 64);
    fake_https_reply_of_size("/over", 65);

    char small[64];
    got = 0;
    memset(small, 'A', sizeof(small));
    check("https", "a body of cap-1 bytes is accepted",
          cap_https_get("http://h/fits", small, sizeof(small), &got) == ESP_OK
          && got == 63 && small[63] == '\0');

    memset(small, 'A', sizeof(small));
    check("https", "a body of cap bytes is refused with ESP_ERR_INVALID_SIZE",
          cap_https_get("http://h/exact", small, sizeof(small), NULL)
          == ESP_ERR_INVALID_SIZE);
    check("https", "and nothing is written to the caller's buffer",
          small[0] == 'A');

    check("https", "a body over cap is refused the same way",
          cap_https_get("http://h/over", small, sizeof(small), NULL)
          == ESP_ERR_INVALID_SIZE);

    /* With no link there is no request, and the tcp error passes through
     * rather than being flattened. "The panel has no address yet" is the only
     * failure in this capability that fixes itself, so it is the one a caller
     * most needs to be able to see - and it used to arrive as the same
     * ESP_FAIL as a read that died halfway. */
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    check("https", "with no address the tcp code passes through",
          cap_https_get("http://h/fits", small, sizeof(small), NULL)
          == ESP_ERR_INVALID_STATE);
    check("https", "and cap_https_why says which of the two it was",
          strstr(cap_https_why(), "address") != NULL);
    fake_tcp_set_up(ESP_OK);
    check("https", "cap_https_why is empty after a call that worked",
          cap_https_get("http://h/fits", small, sizeof(small), NULL) == ESP_OK
          && cap_https_why()[0] == '\0');

    /* cap_https_request_stream(): any status streams its body with the status and content type; HEAD streams nothing;
     * the method, headers and binary body are what the double records. */
    fake_https_reply("/missing", "nope");
    fake_https_status(404);
    fake_https_content_type("text/plain");
    fake_https_reply_of_size("/big", 5000);
    fake_https_stream_chunk_size(512);
    static unsigned char sunk[6000];
    size_t sunk_total = 0;
    int pieces = 0;
    struct sink_state { unsigned char *bytes; size_t *total; int *pieces; } state = { sunk, &sunk_total, &pieces };
    bool (*sink)(const void *, size_t, void *) = contract_collect;
    const cap_https_header_t sent[] = { { "X-Test", "v" } };
    const unsigned char binary[] = { 0, 1, 0, 2 };
    cap_https_request_t put = { "PUT", "http://h/missing", sent, 1, binary, sizeof(binary) };
    check("https", "a 404 is ESP_OK with its status, content type and body",
          cap_https_request_stream(&put, &reply, sink, &state) == ESP_OK && reply.status == 404
          && !strcmp(reply.content_type, "text/plain") && sunk_total == 4 && !memcmp(sunk, "nope", 4));
    check("https", "the method, headers and binary body are what was sent",
          !strcmp(fake_https_last_method(), "PUT") && strstr(fake_https_last_request_headers(), "X-Test: v\n")
          && fake_https_last_body_len() == sizeof(binary) && !memcmp(fake_https_last_body(), binary, sizeof(binary)));
    sunk_total = 0; pieces = 0;
    cap_https_request_t big = { "GET", "http://h/big", NULL, 0, NULL, 0 };
    check("https", "a body larger than the piece size arrives in pieces, all of it",
          cap_https_request_stream(&big, &reply, sink, &state) == ESP_OK && sunk_total == 5000 && pieces > 1);
    sunk_total = 0; pieces = 0;
    cap_https_request_t head = { "HEAD", "http://h/big", NULL, 0, NULL, 0 };
    check("https", "HEAD reports the length and streams nothing",
          cap_https_request_stream(&head, &reply, sink, &state) == ESP_OK && reply.length == 5000 && pieces == 0);
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    check("https", "with no address the tcp code passes through, as for the other entries",
          cap_https_request_stream(&big, &reply, sink, &state) == ESP_ERR_INVALID_STATE);
    fake_tcp_set_up(ESP_OK);
    check("https", "a request after a refused one works",
          cap_https_request_stream(&big, &reply, sink, &state) == ESP_OK);
#endif
}

/* --------------------------------------------------------------- control */

static bool claimed_a, claimed_b;

static bool handler_a(const char *line) { (void) line; claimed_a = true; return true; }
static bool handler_b(const char *line) { (void) line; claimed_b = true; return true; }

static void contract_control(void)
{
    check("control", "registering with no prefix is refused",
          cap_control_register(NULL, handler_a) == false);
    check("control", "registering with no handler is refused",
          cap_control_register("CONTRACTX", NULL) == false);

    bool first = cap_control_register("CONTRACTX", handler_a);
    check("control", "a free verb is accepted", first == true);
    check("control", "the same verb twice is refused rather than resolved - "
                     "picking a winner would make behaviour depend on link "
                     "order",
          cap_control_register("CONTRACTX", handler_b) == false);

    claimed_a = claimed_b = false;
    check("control", "a line that is exactly the verb reaches its handler",
          cap_control_dispatch("CONTRACTX") == true && claimed_a);

    claimed_a = false;
    check("control", "the verb followed by a space and an argument does too",
          cap_control_dispatch("CONTRACTX now") == true && claimed_a);

    claimed_a = false;
    check("control", "a longer word starting with the verb does NOT - the "
                     "match ends at a space or the end of the line",
          cap_control_dispatch("CONTRACTXTRA") == false && !claimed_a);

    check("control", "an unclaimed line is refused so another reader can have "
                     "it",
          cap_control_dispatch("NOTHINGCLAIMSTHIS") == false);
    check("control", "and the loser of a duplicate registration never runs",
          claimed_b == false);
}

/* ----------------------------------------------------------------- store */

static void contract_store(void)
{
    check("store", "the origin is never NULL, so a caller may print it",
          cap_store_origin() != NULL);

#ifndef CAP_CONTRACT_HOST
    s_skipped += 5;   /* the five store cases below */
#else
    /* An image composed with this capability whose application forgot to
     * register is a real composition mistake, and it has to look like an
     * empty catalogue rather than a crash. Only reachable on the host: on a
     * panel the application has already registered and there is no way to
     * un-register without breaking the panel under test. */
    cap_store_provide(NULL, NULL, NULL, NULL);
    check("store", "with nothing provided the origin is empty, not NULL",
          cap_store_origin() != NULL && cap_store_origin()[0] == '\0');

    char out[32];
    memset(out, 'A', sizeof(out));
    cap_store_channel(out, sizeof(out));
    check("store", "and the channel is emptied rather than left as it was",
          out[0] == '\0');

    memset(out, 'A', sizeof(out));
    check("store", "and there is no set", cap_store_set(out, sizeof(out)) == false);

    char why[64] = {0};
    check("store", "and a follow is refused with ESP_ERR_INVALID_STATE",
          cap_store_follow("https://x/", why, sizeof(why))
          == ESP_ERR_INVALID_STATE);
    check("store", "and says the image has no store",
          strstr(why, "no store") != NULL);
#endif
}

/* ------------------------------------------------------------------ time */

static void contract_time(void)
{
    /* On a panel this runs against a capability the application has already
     * registered, so the only thing assertable everywhere is the shape of the
     * answer: whatever state the board is in, a time it will not vouch for is
     * never handed out as though it were one.
     *
     * That is the whole contract in one line. There is no value of time_t
     * that means "I do not know", so a capability that let an untrustworthy
     * instant through would be indistinguishable, at the call site, from one
     * that worked - and the caller would draw 1970 believing it. */
    time_t t = 4242;
    char buf[16];
    bool have = cap_time_now(&t);

    memset(buf, 'A', sizeof(buf));
    size_t n = cap_time_format(buf, sizeof(buf), "%H:%M");

    check("time", "the state is one of the three and never anything else",
          cap_time_state() == CAP_TIME_UNASKED
          || cap_time_state() == CAP_TIME_WAITING
          || cap_time_state() == CAP_TIME_SYNCED);
    check("time", "a time is offered exactly when the state says it is synced",
          have == (cap_time_state() == CAP_TIME_SYNCED));
    check("time", "and the two answers agree: text where there is a time, an "
                  "empty string where there is not",
          (n > 0) == have);
    check("time", "the buffer is terminated either way, so a caller that "
                  "ignores the length prints nothing rather than the stack",
          memchr(buf, '\0', sizeof(buf)) != NULL);
    check("time", "an unsynced clock leaves the caller's variable alone "
                  "rather than filling it with 1970",
          have || t == 4242);

#ifdef CAP_CONTRACT_HOST
    /* An image composed with this capability whose application never called
     * cap_time_provide(). Only reachable on the host: on a panel the
     * application has registered by the time anything runs, and there is no
     * way to un-register without breaking the panel under test. */
    cap_time_provide(NULL, NULL, NULL, NULL);
    check("time", "with nothing provided the state is UNASKED",
          cap_time_state() == CAP_TIME_UNASKED);
    check("time", "and there is no time to be had",
          cap_time_now(NULL) == false);

    memset(buf, 'A', sizeof(buf));
    check("time", "and the format empties the buffer rather than leaving it "
                  "as it was",
          cap_time_format(buf, sizeof(buf), "%H:%M") == 0 && buf[0] == '\0');
    check("time", "and a sync is refused with ESP_ERR_INVALID_STATE rather "
                  "than reported as done",
          cap_time_sync() == ESP_ERR_INVALID_STATE);

    /* Put the harness's scripted panel back, so a suite that runs this before
     * something else does not leave the capability empty. */
    fake_captime_waiting();
#else
    s_skipped += 4;   /* the four time cases above */
#endif
}

/* ------------------------------------------------------------------ ssdp */

static bool never_called(const char *loc, const char *usn, void *user)
{
    (void) loc; (void) usn;
    *(int *) user += 1;
    return true;
}

static void contract_ssdp(void)
{
    int hits = 0;
    esp_err_t err = cap_ssdp_search("urn:contract:nothing", 50, never_called,
                                    &hits);
    /* Whatever went wrong, a search nobody answered is not ESP_OK. A plugin
     * treating OK as "there are devices" is the reason this is a contract and
     * not a preference. */
    check("ssdp", "a search nothing answers is not ESP_OK", err != ESP_OK);
    check("ssdp", "and the callback is not invoked for a responder that is "
                  "not there", hits == 0);
}

/* ------------------------------------------------------------------- tls */

static void contract_tls(void)
{
    check("tls", "a handshake that cannot happen yields NULL",
          cap_tls_connect("no-such-host.invalid", 443, 50) == NULL);
    check("tls", "writing to a NULL connection is -1, never a crash",
          cap_tls_write(NULL, "x", 1) == -1);
    check("tls", "reading from one is -1 as well",
          cap_tls_read(NULL, s_buf, 1) == -1);
    cap_tls_close(NULL);
    check("tls", "closing NULL is ignored", true);
}

/* ------------------------------------------------------------------ wasm */

static void contract_wasm(void)
{
    static const uint8_t not_a_module[16] = { 0xde, 0xad, 0xbe, 0xef };
    check("wasm", "something that is not a module does not open",
          cap_wasm_open(not_a_module, sizeof(not_a_module), 4096, 4096) == NULL);

    bool ok = true;
    int32_t v = cap_wasm_call_i32(NULL, "add", 1, 2, &ok);
    check("wasm", "calling into no app writes ok=false before anything else",
          ok == false && v == 0);

    cap_wasm_close(NULL);
    check("wasm", "closing NULL is ignored", true);
}

/* ------------------------------------------------------------------- run */

int cap_contract_run(cap_contract_report_t report)
{
    s_report = report;
    s_fails = 0;
    s_skipped = 0;

    contract_tcp();
    contract_https();
    contract_control();
    contract_store();
    contract_time();
    contract_ssdp();
    contract_tls();
    contract_wasm();
    return s_fails;
}

int cap_contract_skipped(void) { return s_skipped; }
