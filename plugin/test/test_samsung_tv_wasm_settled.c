/* @req PLG-62
 * @req PLG-20
 *
 * samsung_tv_wasm.c's settled() decides what a finished channel job does to
 * the credential, and it is `static` on purpose - nothing outside this
 * plugin has any business reaching into a mid-flight pairing decision.
 * That privacy is also why this plugin has never had a host test
 * (test_wasm_conformance.py and test_qemu.py's `samsungwasm` case are its
 * plugin.json's own stated coverage): a wasm-hosted plugin's EMBED_FILES
 * names a CMake build variable (`${WASM_OUT}`, chan.c's own compiled
 * output), and plugin/host/harness.py's embed_stub() reads that text
 * literally rather than expanding it - so `harness.py test samsung-tv-wasm`
 * fails before it reaches any test, on every plugin in this family, not
 * just this one. That gap is pre-existing and out of scope for this fix;
 * this file does not go through harness.py at all, the same way
 * test_samsung_proto.c and test_cap_keep_wasm.c already do not.
 *
 * What this proves is entirely a host question and does not need the
 * module the gap above is about: whether the shim still applies
 * tv_pairing_apply()'s answer once a job the module ran has already told
 * it the pairing failed - the failure branch that used to call
 * tv_pairing_apply() and throw its answer away, so a token the TV had
 * already revoked kept being resent, and kept coming back after a reboot,
 * because neither the module's own cached copy (tv_token_set) nor the
 * secret persisted through `keep` (tv_keep_persist_token) ever heard about
 * the clear. What this does not prove: that a real TV's refusal reaches
 * this branch with the right `result` code, or anything about h_hello()
 * parsing a freshly issued token out of a live channel - both are the real
 * interpreter's half of the story, proven by the two suites plugin.json
 * already names.
 *
 * settled() is reached by compiling this file as the same translation unit
 * as samsung_tv_wasm.c (by #include, not by widening its visibility) -
 * the same technique plugin/plugins/calc-conformance/conf_native.c already
 * uses for another plugin's test - which is also why this build is by hand
 * rather than through harness.py's compose(): nothing else may compile
 * samsung_tv_wasm.c into this binary a second time.
 *
 * chan_wasm_start/chan_wasm_end are declared `extern` and read only inside
 * ensure() (never called here) and inside settled()'s own diagnostic
 * printf, where their difference is taken as a byte count for a `%u` field
 * nothing in this file asserts on. Defining them as two unrelated objects
 * makes that one subtraction technically unspecified, not unsafe - no
 * bounds are read through it, nothing dereferences the result - so a fixed
 * 8-byte stand-in for chan.wasm buys a real module compiled by wasi-sdk
 * nothing here needs.
 *
 *     IDF_PATH=/opt/esp/idf
 *     CJSON=$(cd ../../panel/managed_components/espressif__cjson/cJSON 2>/dev/null \
 *            && pwd || echo $IDF_PATH/components/json/cJSON)
 *     cc -Wall -Wextra -Werror -pthread -std=gnu17 \
 *        -o test_samsung_tv_wasm_settled test_samsung_tv_wasm_settled.c \
 *        ../plugins/samsung-proto/samsung_proto.c \
 *        ../host/fakes/fake_cap_wasm.c ../host/fakes/fake_cap_control.c \
 *        ../caps/cap_control/cap_control.c ../host/fakes/fake_cap_keep.c \
 *        ../host/fakes/fake_cap_ws.c ../caps/cap_wasm/cap_wasm_async.c \
 *        ../host/core/host_shim.c ../host/fakes/fake_reset.c \
 *        "$CJSON/cJSON.c" \
 *        -I../plugins/samsung-tv-wasm -I../plugins/samsung-proto/include \
 *        -I../caps/cap_wasm/include -I../caps/cap_control/include \
 *        -I../caps/cap_ws/include -I../caps/cap_keep/include \
 *        -I../../panel/components/plug/include \
 *        -I../host/shim -I../host/core -I../host/fakes -I"$CJSON" \
 *     && ./test_samsung_tv_wasm_settled
 *
 * Deliberately not panel/components/plug/plug.c, host/core/host_plug.c,
 * host_tasks.c or host_console.c: this file never drives the plug_api_t
 * contract (no plug_tick(), no generated set table), only settled()
 * directly, so it needs none of what those exist to run.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fakes.h"

/* CMakeLists.txt's own -D for this component, in the one place a plugin's
 * `keep` keys go under its own id rather than native samsung-tv's. */
#define CAP_KEEP_ID "samsung-tv-wasm"
#include "samsung_tv_wasm.c"

/* test_samsung_proto.c's own tally, not host_plug.c's hp_check()/hp_done() -
 * this binary does not link plug.c (see plug_refresh()/plug_every() below),
 * and host_plug.c wants it for hp_boot()/hp_open(), which this file never
 * calls; a local copy is smaller than pulling in and stubbing the rest of
 * that runtime a second time. */
static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* See the file header: a stand-in for chan.wasm, not a module. Neither
 * symbol is dereferenced here - only subtracted, in a printf field this
 * file does not assert on - so the content is irrelevant; zeroed rather
 * than echoing FAKE_MODULE's magic bytes below, which would read as if it
 * mattered here too. */
const uint8_t chan_wasm_start[8] asm("_binary_chan_wasm_start") = { 0 };
const uint8_t chan_wasm_end[1] asm("_binary_chan_wasm_end") = { 0 };

/* The four magic bytes cap_wasm_open()'s fake checks for, plus four bytes of
 * padding to clear its `len < 8` refusal - a different buffer from the pair
 * above, and, unlike them, actually read (by the fake's own memcmp). */
static const uint8_t FAKE_MODULE[8] = { 0x00, 'a', 's', 'm', 0, 0, 0, 0 };

/* This file drives settled() directly rather than through plug_tick(), so
 * panel/components/plug/plug.c - and the generated set table it reads -
 * are not part of this build; nothing here exercises the rest of the
 * plug_api_t contract. samsung_tv_wasm_api still names plug_refresh()/
 * plug_every() by pointer (init/tick do), which is enough for the linker to
 * want them defined even though this test never calls into a path that
 * reaches them. */
void plug_refresh(const char *state_json) { (void) state_json; }
void plug_every(uint32_t ms) { (void) ms; }

/* The one arrangement both cases below share: a fresh fake, an open app,
 * and a channel job in flight - what differs between them is only what
 * s_cred already holds when settled() runs. */
static void open_fake_channel_job(void)
{
    fake_reset_all();
    s_app = cap_wasm_open(FAKE_MODULE, sizeof FAKE_MODULE, MODULE_STACK,
                          MODULE_HEAP);
    ok(s_app != NULL, "the fake module opens");
    s_running = JOB_CHANNEL;
}

static void a_revoked_pairing_clears_what_a_fresh_one_set(void)
{
    open_fake_channel_job();

    /* The token a previous, successful pairing left behind - what
     * tv_keep_restore() would put back after a reboot, or what a hello
     * earlier in this session issued. Neither path is reachable through
     * this fake (chan.c's own import calls, h_hello included, only run
     * under a real interpreter), so seeding s_cred directly is the honest
     * stand-in for "the shim already believes it is paired". */
    snprintf(s_cred.token, sizeof s_cred.token, "%s", "12345678");

    /* A value a real clear never produces, so "tv_token_set was never
     * called" and "it was called with the module's own now-empty copy"
     * read differently below - fake_wasm_last_text() answers NULL for
     * either an untouched buffer or a call that really did send "". */
    cap_wasm_call_with_text(s_app, "sentinel_probe", "SENTINEL");
    int before = fake_wasm_call_count();

    settled(6);   /* chan.c's R_* code 6: ms.channel.unauthorized */

    ok(s_cred.token[0] == 0,
       "the shim's own copy of the token is cleared");
    ok(fake_wasm_last_text() == NULL,
       "tv_token_set ran with the cleared token - the sentinel would "
       "still be sitting there if settled() had thrown away "
       "tv_pairing_apply()'s return value the way it used to");
    /* == , not >= : settled() always spends 2 calls on tv_report/tv_chan
     * before it ever reaches the credential (see the mirror test below), so
     * a >= here would still pass against the pre-fix code that skipped
     * tv_token_set/tv_keep_persist_token entirely - the middle check above
     * is what actually catches that regression, and this one is only as
     * tight as it looks when it demands the exact count. */
    ok(fake_wasm_call_count() == before + 4,
       "both tv_token_set and tv_keep_persist_token ran, not just the "
       "in-RAM clear - a token the TV revoked has to stop coming back "
       "out of `keep` after a reboot too");
}

/* The mirror case: a pairing that never succeeded has nothing to clear, so
 * neither call should run - the "only write what changed" discipline cuts
 * both ways, and a fix that called these two unconditionally would pass the
 * test above and still rewrite an empty secret into `keep` on every single
 * disconnect. */
static void a_pairing_that_was_never_made_clears_nothing(void)
{
    open_fake_channel_job();
    memset(&s_cred, 0, sizeof s_cred);
    int before = fake_wasm_call_count();

    settled(7);   /* chan.c's R_* code 7: the prompt timed out */

    /* settled() always asks the module for tv_report and tv_chan before it
     * gets to the credential at all - the +2 is that unconditional pair,
     * not a clear. */
    ok(fake_wasm_call_count() == before + 2,
       "an already-empty credential calls neither tv_token_set nor "
       "tv_keep_persist_token");
}

int main(void)
{
    a_revoked_pairing_clears_what_a_fresh_one_set();
    a_pairing_that_was_never_made_clears_nothing();
    printf("samsung-tv-wasm/settled: %d checks, %d failures\n", checks,
           fails);
    return fails ? 1 : 0;
}
