/* @req PLG-62
 *
 * cap_wol_wasm_wake(), against the fake `wol` every host tier gets.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_wol_wasm test_cap_wol_wasm.c \
 *        ../host/fakes/fake_cap_wol.c ../host/fakes/fake_reset.c \
 *        -I../caps/cap_wol/include -I../caps/cap_wasm/include \
 *        -I../host/shim -I../host/fakes
 *
 * What this proves: the "mac_hex|ip_or_empty" argument cap_wol_wasm.h's one
 * import entry takes is parsed into the same six bytes and the same
 * (possibly NULL) IP string a linked plugin would have handed cap_wol_wake()
 * directly - the thing a WASM module cannot be trusted to get right on its
 * own, because it has no cap_wol.h to typecheck against, only the string
 * this file's own header comment documents. What it cannot prove: that a
 * real NIC wakes on the bytes cap_wol_wake() builds from them - that is
 * test_wol_frame.c's job, unchanged by this bridge existing.
 */
#include <stdio.h>
#include <string.h>

#include "cap_wol_wasm.h"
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

/* A malformed `args` refused before cap_wol_wake() is ever reached - short
 * hex and a bad nibble are the same outcome for a different reason, so one
 * helper checks both, the way test_wol_frame.c's frame_for() checks one
 * shape of packet for several MACs. */
static void expect_bad_args(const char *args, const char *why)
{
    fake_reset_all();
    fake_wol_set_up(ESP_OK);
    int32_t r = cap_wol_wasm_wake(args);
    char what[96];
    snprintf(what, sizeof what, "%s is refused as bad args", why);
    ok(r == CAP_WOL_WASM_BAD_ARGS, what);
    snprintf(what, sizeof what, "and cap_wol_wake() is never reached (%s)", why);
    ok(fake_wol_send_count() == 0, what);
}

/* cap_wol_wake() itself refusing, for whichever esp_err_t reason, comes back
 * as CAP_WOL_WASM_FAIL rather than a re-signed esp_err_t a module has no way
 * to interpret - checked for two different reasons because ESP_FAIL (-1) is
 * the one value that would collide with this file's own success return (1)
 * under a naive negation. */
static void expect_fail(esp_err_t err, const char *why)
{
    fake_reset_all();
    fake_wol_set_up(err);
    int32_t r = cap_wol_wasm_wake("04b9e3000001|");
    char what[96];
    snprintf(what, sizeof what, "a refusal (%s) comes back as CAP_WOL_WASM_FAIL",
             why);
    ok(r == CAP_WOL_WASM_FAIL, what);
    ok(fake_wol_send_count() == 1,
       "the call still reached cap_wol_wake() - this is a false return, not "
       "a skipped one");
}

int main(void)
{
    /* A copy sent, with a unicast target: the ordinary case. */
    fake_reset_all();
    fake_wol_set_up(ESP_OK);
    int32_t r = cap_wol_wasm_wake("04b9e3000001|192.168.1.42");
    ok(r == 1, "a good call reports 1");
    ok(fake_wol_send_count() == 1, "and reached cap_wol_wake() exactly once");
    ok(fake_wol_last_mac() && !strcmp(fake_wol_last_mac(), "04:b9:e3:00:00:01"),
       "with the MAC parsed byte for byte, not just character for character");
    ok(fake_wol_last_ip() && !strcmp(fake_wol_last_ip(), "192.168.1.42"),
       "and the IP field carried through unchanged");

    /* An empty ip field means NULL, not "", the same distinction
     * cap_wol_wake()'s own header draws for last_ip. */
    fake_reset_all();
    fake_wol_set_up(ESP_OK);
    r = cap_wol_wasm_wake("04b9e3000001|");
    ok(r == 1, "no ip field still reports 1");
    ok(fake_wol_last_ip() == NULL,
       "and last_ip reached cap_wol_wake() as NULL, not an empty string - a "
       "plugin with no last-known address gets exactly what it would have "
       "passed by hand");

    /* Upper- and lower-case hex both decode; mixed case does not confuse the
     * nibble reader. */
    fake_reset_all();
    fake_wol_set_up(ESP_OK);
    r = cap_wol_wasm_wake("04B9e3000001|");
    ok(r == 1 && fake_wol_last_mac()
       && !strcmp(fake_wol_last_mac(), "04:b9:e3:00:00:01"),
       "mixed-case hex still decodes to the same six bytes");

    /* Too few hex characters: refused before cap_wol_wake() is ever called,
     * not handed six bytes of whatever was in the buffer. */
    expect_bad_args("04b9e3|", "a short mac_hex field");

    /* A character outside 0-9a-fA-F is refused the same way. */
    expect_bad_args("04b9e300000g|", "a non-hex nibble");

    /* The IP stack refusing (the fake's own default) and ESP_FAIL (-1, the
     * one value that would collide with this file's own success return of 1
     * under a naive negation) both land on the same CAP_WOL_WASM_FAIL. */
    expect_fail(ESP_ERR_INVALID_STATE, "the IP stack is not up");
    expect_fail(ESP_FAIL, "ESP_FAIL");

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
