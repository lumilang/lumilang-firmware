/* @req PLG-62
 * @req PLG-64
 *
 * cap_https_wasm.h's four entries, held up against a fake `https`.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_https_wasm test_cap_https_wasm.c \
 *        ../caps/cap_wasm/cap_wasm_async.c \
 *        ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_https.c \
 *        ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
 *        -I../caps/cap_https/include -I../caps/cap_wasm/include \
 *        -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
 *     ./test_cap_https_wasm
 *
 * What this proves, and the one thing it cannot.
 * cap_https_wasm_get_work()/post_work() are called directly rather than
 * through cap_https_wasm_get()/post() - the public entries that suspend the
 * module - because fake_cap_wasm.c's cap_wasm_suspend always answers false:
 * it models no interpreter to unwind, which is exactly right for the shim's
 * own refusal path and exactly wrong for proving what a real request hands
 * back. The suspend/resume dance is generic machinery already proven once
 * by cap_ws_wasm and the asyncify-probe module's conformance case, not this
 * file's to re-derive. What is local to THIS capability - running a GET or
 * POST against a fake `https`, mapping its failures to distinct negated
 * codes, and reading the body/why back through the BUF verbs - is exactly
 * what calling the work function directly, with the job it would normally
 * answer left NULL (cap_wasm_async_done(NULL, ...) is a no-op), lets this
 * file check for real.
 */
#include <stdio.h>
#include <string.h>

#include "cap_https_wasm.h"
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* Runs cap_https_wasm_get_work() synchronously, bypassing cap_https_wasm_
 * get()'s suspend - see the file header for why. Sets up the same static
 * request state the public entry would have copied `args` into first. */
static void run_get(const char *url)
{
    snprintf(cap_https_wasm_s_req.url, sizeof cap_https_wasm_s_req.url, "%s", url);
    cap_https_wasm_get_work(NULL, (void *) (uintptr_t) cap_https_wasm_s_gen);
}

static void run_post(const char *url, const char *ctype, const char *hdr,
                     const char *body)
{
    snprintf(cap_https_wasm_s_req.url, sizeof cap_https_wasm_s_req.url, "%s", url);
    snprintf(cap_https_wasm_s_req.content_type,
             sizeof cap_https_wasm_s_req.content_type, "%s", ctype);
    snprintf(cap_https_wasm_s_req.header, sizeof cap_https_wasm_s_req.header,
             "%s", hdr);
    snprintf(cap_https_wasm_s_req.body, sizeof cap_https_wasm_s_req.body, "%s",
             body);
    cap_https_wasm_post_work(NULL, (void *) (uintptr_t) cap_https_wasm_s_gen);
}

static void test_get_success(void)
{
    fake_reset_all();
    fake_https_reply("/api/v2/applications/11101200001",
                     "{\"id\":\"x\",\"version\":\"1.0\"}");

    run_get("http://10.0.0.5:8001/api/v2/applications/11101200001");

    ok(cap_https_wasm_s_answer ==
       (int32_t) strlen("{\"id\":\"x\",\"version\":\"1.0\"}"),
       "the body length crosses back as the answer");

    char buf[128];
    int32_t n = cap_https_wasm_body(buf, sizeof buf);
    ok(n == cap_https_wasm_s_answer && !strcmp(buf, "{\"id\":\"x\",\"version\":\"1.0\"}"),
       "body() reads back exactly what get() fetched");
}

static void test_get_truncates(void)
{
    fake_reset_all();
    fake_https_reply("/big", "0123456789");

    run_get("http://10.0.0.5:8001/big");

    char small[5];
    int32_t n = cap_https_wasm_body(small, sizeof small);
    ok(n == 4 && !strcmp(small, "0123"),
       "body() truncates to the caller's own buffer, NUL included");
}

static void test_post_round_trip(void)
{
    fake_reset_all();
    fake_https_reply("/upnp/control/RenderingControl1", "<reply/>");

    run_post("http://10.0.0.5:9197/upnp/control/RenderingControl1",
             "text/xml; charset=\"utf-8\"",
             "SOAPACTION:\"urn:...#GetVolume\"",
             "<envelope/>");

    ok(cap_https_wasm_s_answer == (int32_t) strlen("<reply/>"),
       "the POST reply's length crosses back");
    ok(!strcmp(fake_https_last_method(), "POST"), "the fake saw a POST");
    ok(!strcmp(fake_https_last_content_type(), "text/xml; charset=\"utf-8\""),
       "the content-type field crossed intact");
    ok(!strcmp(fake_https_last_header(), "SOAPACTION:\"urn:...#GetVolume\""),
       "the extra header field crossed intact");
    ok(!strcmp(fake_https_last_body(), "<envelope/>"),
       "the body field crossed intact - and last, unsplit by any '|' it held");

    char buf[32];
    cap_https_wasm_body(buf, sizeof buf);
    ok(!strcmp(buf, "<reply/>"), "body() reads back the POST's own reply");
}

static void test_post_empty_header(void)
{
    fake_reset_all();
    fake_https_reply("/x", "ok");

    run_post("http://h/x", "text/plain", "", "b");

    ok(cap_https_wasm_s_answer == 2, "a plain POST with no extra header still succeeds");
    ok(fake_https_last_header() == NULL || fake_https_last_header()[0] == '\0',
       "an empty header field reaches the capability as empty, not garbage");
}

/* cap_https_wasm_field()'s split, exercised directly rather than through the
 * public cap_https_wasm_post() entry: that entry's cap_https_wasm_wait()
 * reaches the REAL cap_wasm_async_start() (cap_wasm_async.c is host-portable
 * pthreads, not faked - see this file's own header on why it links it
 * unfaked), which starts a genuine background task before
 * fake_cap_wasm.c's cap_wasm_suspend() refuses it - a real race against
 * every other test's shared fake state, not a synchronous result this file
 * could assert on. The split itself has no such dependency, so it is
 * checked here as what it is: three calls to the same field() helper every
 * multi-field verb in this tree already uses, then the direct copy that
 * takes the body field's remainder whole. */
static void test_post_field_split(void)
{
    char url[CAP_HTTPS_WASM_URL_MAX], ctype[CAP_HTTPS_WASM_CTYPE_MAX];
    char hdr[CAP_HTTPS_WASM_HDR_MAX], body[CAP_HTTPS_WASM_BODY_ARG_MAX];
    const char *args = "http://h/x|text/plain|K:v|body|with|pipes";

    args = cap_https_wasm_field(args, url, sizeof url);
    args = cap_https_wasm_field(args, ctype, sizeof ctype);
    args = cap_https_wasm_field(args, hdr, sizeof hdr);
    snprintf(body, sizeof body, "%s", args);

    ok(!strcmp(url, "http://h/x"), "the url field splits at the first '|'");
    ok(!strcmp(ctype, "text/plain"), "the content-type field splits next");
    ok(!strcmp(hdr, "K:v"), "the header field splits next");
    ok(!strcmp(body, "body|with|pipes"),
       "the body field takes the remainder unsplit, '|' and all");
}

static void test_not_found(void)
{
    fake_reset_all();
    fake_https_fail("/missing", ESP_ERR_NOT_FOUND);

    run_get("http://h/missing");

    ok(cap_https_wasm_s_answer == -(int32_t) ESP_ERR_NOT_FOUND,
       "a name that does not resolve is the negated esp_err_t, not a length");
}

static void test_timeout(void)
{
    fake_reset_all();
    fake_https_fail("/slow", ESP_ERR_TIMEOUT);

    run_get("http://h/slow");

    ok(cap_https_wasm_s_answer == -(int32_t) ESP_ERR_TIMEOUT,
       "a handshake that runs out of time is reported the same way");
}

static void test_too_large(void)
{
    fake_reset_all();
    fake_https_reply_of_size("/huge", CAP_HTTPS_WASM_BODY_MAX + 64);

    run_get("http://h/huge");

    ok(cap_https_wasm_s_answer == -(int32_t) ESP_ERR_INVALID_SIZE,
       "a response too large for this file's own buffer refuses rather than truncates");
    ok(cap_https_wasm_s_resp_len == 0, "and nothing is left to read back as a body");
}

static void test_no_connection(void)
{
    fake_reset_all();
    /* No rule programmed for this URL at all - the fake's own stand-in for
     * "nothing answered on this host". */
    run_get("http://nowhere/x");

    ok(cap_https_wasm_s_answer == -(int32_t) CAP_HTTPS_ERR_NO_CONNECTION,
       "an unreachable host is the negated no-connection code, still strictly negative");
}

static void test_no_network(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);

    run_get("http://h/x");

    ok(cap_https_wasm_s_answer == -(int32_t) ESP_ERR_INVALID_STATE,
       "no interface holding an address is reported as that exact negated code");
    ok(fake_https_call_count() == 0,
       "no network is answered before transact() counts a call at all");
}

static void test_why(void)
{
    fake_reset_all();
    fake_https_fail_why("/x", ESP_FAIL, "the answer stopped part way, 4 of 9 bytes");

    run_get("http://h/x");

    ok(cap_https_wasm_s_answer == -1,
       "ESP_FAIL, already negative, is not flipped positive by the negation");

    char buf[128];
    int32_t n = cap_https_wasm_why(buf, sizeof buf);
    ok(n == (int32_t) strlen("the answer stopped part way, 4 of 9 bytes")
       && !strcmp(buf, "the answer stopped part way, 4 of 9 bytes"),
       "why() reads back the mechanism cap_https_why() reported");
}

int main(void)
{
    test_get_success();
    test_get_truncates();
    test_post_round_trip();
    test_post_empty_header();
    test_post_field_split();
    test_not_found();
    test_timeout();
    test_too_large();
    test_no_connection();
    test_no_network();
    test_why();

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
