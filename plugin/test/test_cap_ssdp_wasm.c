/* @req PLG-62
 * @req PLG-64
 *
 * cap_ssdp_wasm.h's three entries, held up against a fake `ssdp`.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ssdp_wasm test_cap_ssdp_wasm.c \
 *        ../caps/cap_wasm/cap_wasm_async.c \
 *        ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_ssdp.c \
 *        ../host/fakes/fake_cap_tcp.c ../host/fakes/fake_reset.c \
 *        -I../caps/cap_ssdp/include -I../caps/cap_wasm/include \
 *        -I../caps/cap_tcp/include -I../host/shim -I../host/fakes -lpthread
 *     ./test_cap_ssdp_wasm
 *
 * What this proves, and the one thing it cannot. cap_ssdp_wasm_search_work()
 * is called directly rather than through cap_ssdp_wasm_search() - the public
 * entry that suspends the module - because fake_cap_wasm.c's cap_wasm_suspend
 * always answers false: it models no interpreter to unwind, which is exactly
 * right for the shim's own refusal path (there is nothing here to test that
 * path against but a module that cannot suspend) and exactly wrong for
 * proving what a real search hands back. cap_ws_wasm.h has the same bound and
 * the same answer to it: the suspend/resume dance itself is generic
 * machinery, already proven once by cap_ws_wasm and the asyncify-probe
 * module's conformance case, not this file's to re-derive. What is local to
 * THIS capability - collecting N raw hits, truncating at
 * CAP_SSDP_WASM_HITS, and reading them back through select()/location() - is
 * exactly what calling the work function directly, with the job it would
 * normally answer left NULL (cap_wasm_async_done(NULL, ...) is a no-op),
 * lets this file check for real.
 */
#include <stdio.h>
#include <string.h>

#include "cap_ssdp_wasm.h"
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

/* Runs the search synchronously, bypassing cap_ssdp_wasm_search()'s suspend -
 * see the file header for why. Sets up the same static search-args state the
 * public entry would have parsed out of "st|timeout_ms" before starting it. */
static void run_search(const char *st, int timeout_ms)
{
    snprintf(cap_ssdp_wasm_s_search.st, sizeof cap_ssdp_wasm_s_search.st,
             "%s", st);
    cap_ssdp_wasm_s_search.timeout_ms = timeout_ms;
    cap_ssdp_wasm_s_n = 0;
    cap_ssdp_wasm_s_sel = -1;
    cap_ssdp_wasm_search_work(NULL, (void *) (uintptr_t) cap_ssdp_wasm_s_gen);
}

static void test_multiple_hits(void)
{
    fake_reset_all();
    fake_ssdp_add_hit("http://10.0.0.5:8080/desc.xml", "uuid:a");
    fake_ssdp_add_hit("http://10.0.0.6:8080/desc.xml", "uuid:b");
    fake_ssdp_add_hit("http://10.0.0.7:8080/desc.xml", "uuid:c");

    run_search("ssdp:all", 2500);

    ok(cap_ssdp_wasm_s_answer == 3, "three distinct hits are reported");
    ok(fake_ssdp_last_st() && !strcmp(fake_ssdp_last_st(), "ssdp:all"),
       "the search target crossed intact");
    ok(fake_ssdp_last_timeout_ms() == 2500, "and the timeout with it");

    ok(cap_ssdp_wasm_select("1") == (int32_t) strlen("http://10.0.0.6:8080/desc.xml"),
       "select() reports the length of the hit it moved the cursor to");
    char buf[64];
    int32_t n = cap_ssdp_wasm_location(buf, sizeof buf);
    ok(n == (int32_t) strlen("http://10.0.0.6:8080/desc.xml")
       && !strcmp(buf, "http://10.0.0.6:8080/desc.xml"),
       "location() reads back exactly the hit select() pointed at");

    ok(cap_ssdp_wasm_select("0") > 0, "the first hit is reachable too");
    cap_ssdp_wasm_location(buf, sizeof buf);
    ok(!strcmp(buf, "http://10.0.0.5:8080/desc.xml"), "and is the first one");
}

static void test_truncation_boundary(void)
{
    fake_reset_all();
    char loc[32];
    for (int i = 0; i < CAP_SSDP_WASM_HITS + 2; i++) {
        snprintf(loc, sizeof loc, "http://10.0.1.%d:80/d.xml", i);
        fake_ssdp_add_hit(loc, "uuid:x");
    }

    run_search("ssdp:all", 2500);

    ok(cap_ssdp_wasm_s_answer == CAP_SSDP_WASM_HITS,
       "more responders than CAP_SSDP_WASM_HITS truncates, does not overflow");
    ok(cap_ssdp_wasm_select("7") >= 0, "the last kept slot is reachable");
    ok(cap_ssdp_wasm_select("8") == -1,
       "one past the truncation boundary is out of range");
}

static void test_no_hits(void)
{
    fake_reset_all();
    /* A responder with no LOCATION header is not a hit at all - the search
     * still runs its full course and finds nothing worth reporting, which is
     * indistinguishable here from a real M-SEARCH nobody answered before its
     * timeout: cap_ssdp_search() only returns once, either way. */
    fake_ssdp_add_headerless();

    run_search("ssdp:all", 2500);

    ok(cap_ssdp_wasm_s_answer < 0, "no hits is reported as a refusal, not 0");
    ok(cap_ssdp_wasm_s_n == 0, "nothing was stored to select");
    ok(cap_ssdp_wasm_select("0") == -1, "so index 0 is out of range");
}

static void test_refused(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);

    run_search("ssdp:all", 2500);

    ok(cap_ssdp_wasm_s_answer == -(int32_t) ESP_ERR_INVALID_STATE,
       "the stack being down is reported as that exact negated code");
    ok(fake_ssdp_search_count() == 0,
       "cap_ssdp_search() itself was never reached to count a search");
}

int main(void)
{
    test_multiple_hits();
    test_truncation_boundary();
    test_no_hits();
    test_refused();

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
