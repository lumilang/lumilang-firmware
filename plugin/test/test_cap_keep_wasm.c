/* @req PLG-62
 *
 * cap_keep_wasm.h's own contract, held up to the light the way test_cap_keep.c
 * holds cap_keep.h's up: this compiles the header directly against
 * fake_cap_keep.c and calls its six host functions, proving the select/read
 * split round-trips a value and that set/set_secret/erase reach the same
 * capability a linked plugin would - not merely that the header parses.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_keep_wasm test_cap_keep_wasm.c \
 *        ../host/fakes/fake_cap_keep.c -I../caps/cap_keep/include \
 *        -I../caps/cap_wasm/include -I../host/shim -I../host/fakes \
 *        -DCAP_KEEP_ID='"test-plugin"'
 *
 * What this proves: that select answers a length (or a negative esp_err_t)
 * and read hands back exactly those bytes; that select_secret and select
 * write into the one shared buffer without needing two; that set/set_secret
 * parse "key|value" on the first '|' only, so a value holding one of its own
 * is not truncated; and that a secret set through this door is invisible to
 * an ordinary select, the same refusal cap_keep.h itself makes.
 *
 * What this cannot prove: that a real WASM module's bounds-checked buffer
 * behaves like a plain `char *` here does, or that the import table
 * publishes these six under the names chan.c imports them by -
 * test_wasm_conformance.py and test_qemu.py's `samsungwasm` case are what
 * calls them through the real interpreter and the real import table.
 */
#include <stdio.h>
#include <string.h>

#include "cap_keep_wasm.h"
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

static void test_select_and_read(void)
{
    char buf[CAP_KEEP_VALUE_MAX + 1];

    fake_reset_all();
    ok(cap_keep_wasm_select("ip") == -(int32_t) ESP_ERR_NOT_FOUND,
       "selecting a key never written is a negated NOT_FOUND");

    fake_keep_seed(CAP_KEEP_ID, "ip", "10.0.0.7");
    int32_t n = cap_keep_wasm_select("ip");
    ok(n == 8, "select answers the length of the value it found");
    ok(cap_keep_wasm_read(buf, sizeof buf) == 8 && !strcmp(buf, "10.0.0.7"),
       "and read hands back exactly those bytes");

    /* A smaller cap truncates the way cap_ws_wasm_msg does - the module's own
     * buffer, not a copy the caller controls the size of. */
    ok(cap_keep_wasm_read(buf, 4) == 3 && !strcmp(buf, "10."),
       "a read into a smaller buffer is truncated, terminator included");
}

static void test_secret_shares_the_buffer(void)
{
    char buf[CAP_KEEP_VALUE_MAX + 1];

    fake_reset_all();
    ok(cap_keep_wasm_select("token") == -(int32_t) ESP_ERR_NOT_FOUND,
       "a secret never written is NOT_FOUND through the secret door too");
    ok(cap_keep_wasm_set_secret("token|s3cret-pairing") == 0,
       "set_secret writes through the door that marks it");
    ok(cap_keep_wasm_select("token") == -(int32_t) ESP_ERR_NOT_ALLOWED,
       "the ordinary select refuses a secret, same as cap_keep_get");

    int32_t n = cap_keep_wasm_select_secret("token");
    ok(n == 14, "select_secret answers the length of the credential");
    ok(cap_keep_wasm_read(buf, sizeof buf) == 14
       && !strcmp(buf, "s3cret-pairing"),
       "and read hands back the credential - the one static buffer both "
       "selects share");

    bool secret = false;
    ok(fake_keep_peek(CAP_KEEP_ID, "token", &secret) != NULL && secret,
       "and the fake agrees it was stored as a secret");
}

static void test_set_splits_on_first_bar_only(void)
{
    char buf[CAP_KEEP_VALUE_MAX + 1];

    fake_reset_all();
    ok(cap_keep_wasm_set("path|/a|b|c") == 0,
       "set splits on the first '|' only");
    ok(cap_keep_wasm_select("path") == 6,
       "the value is everything after that first '|'");
    ok(cap_keep_wasm_read(buf, sizeof buf) == 6 && !strcmp(buf, "/a|b|c"),
       "and every '|' after the key's own survives in it");
}

static void test_set_refusals_are_negated(void)
{
    fake_reset_all();
    ok(cap_keep_wasm_set_secret("k|v") == 0, "a secret set works");
    ok(cap_keep_wasm_set("k|plain") == -(int32_t) ESP_ERR_NOT_ALLOWED,
       "an ordinary set over a secret is a negated NOT_ALLOWED, same sign "
       "convention cap_ws_wasm_open uses for cap_ws_err_t");
}

static void test_erase(void)
{
    char buf[CAP_KEEP_VALUE_MAX + 1];

    fake_reset_all();
    fake_keep_seed(CAP_KEEP_ID, "ip", "10.0.0.7");
    ok(cap_keep_wasm_erase("ip") == 0, "erase always answers 0");
    ok(cap_keep_wasm_select("ip") == -(int32_t) ESP_ERR_NOT_FOUND,
       "and the key is gone");
    ok(cap_keep_wasm_erase("never-set") == 0,
       "erasing what was never there is still 0 - cap_keep_erase's own "
       "idempotence");
    (void) buf;
}

int main(void)
{
    test_select_and_read();
    test_secret_shares_the_buffer();
    test_set_splits_on_first_bar_only();
    test_set_refusals_are_negated();
    test_erase();

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
