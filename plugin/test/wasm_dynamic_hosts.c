/* @req PLG-62
 *
 * cap_wasm_host()'s table stopped being a static s_natives[CAP_WASM_MAX_HOSTS
 * + 1] and became a heap allocation sized to exactly what one call asks for,
 * freed only once a later call has *already* registered its replacement
 * successfully - see cap_wasm.h's own comment on cap_wasm_host() and
 * cap_wasm.c's on s_natives. Nothing in plugin/test/test_wasm_conformance.py
 * or test_wasm_pushed_lifecycle.py calls cap_wasm_host() more than once per
 * process (one plugin's HOSTS[], registered once, for the life of that
 * process), so the free-and-replace path they do not exercise is this
 * driver's whole reason to exist: three calls, three different sizes, one
 * process, against the real WAMR interpreter under whatever sanitizer the
 * build asks for.
 *
 * No .wasm module is opened here. cap_wasm_host() does its work - and its
 * one real hazard, freeing the previous allocation - entirely inside
 * wasm_runtime_register_natives()/free(), before any module ever resolves
 * against the table it built; a module that opens afterwards is
 * test_wasm_conformance.py's job; whether *registering* is safe to repeat is
 * this one's.
 *
 * usage: wasm_dynamic_hosts
 */
#include <stdio.h>

#include "cap_wasm.h"

static int s_bad;

static void ok(const char *what, int cond)
{
    printf("%s  %s\n", cond ? "ok  " : "FAIL", what);
    s_bad += !cond;
}

static void dummy(void) {}

/* CAP_WASM_MAX_HOSTS + 6: comfortably over the design threshold without
 * hard-coding a number that would drift the moment cap_wasm.h's changes. */
#define BIG_N (CAP_WASM_MAX_HOSTS + 6)
static char             s_names[BIG_N][8];
static cap_wasm_host_t  s_big[BIG_N];

int main(void)
{
    cap_wasm_host_t small1[2] = {
        { "h_a", CAP_WASM_HOST_V, (void *) dummy },
        { "h_b", CAP_WASM_HOST_V, (void *) dummy },
    };
    ok("a small table registers ok, as before", cap_wasm_host(small1, 2) == ESP_OK);

    for (int i = 0; i < BIG_N; i++) {
        snprintf(s_names[i], sizeof(s_names[i]), "big%02d", i);
        s_big[i].name = s_names[i];
        s_big[i].kind = CAP_WASM_HOST_V;
        s_big[i].fn   = (void *) dummy;
    }

    /* The warning itself lands on this process's real stderr - the Python
     * driver already captures that (subprocess.run(..., capture_output=True))
     * and checks it against the two numbers printed here, so there is no
     * need to duplicate stderr-capture in C to read it back. */
    printf("expect the warning to name %d and %d\n", BIG_N, CAP_WASM_MAX_HOSTS);
    ok("a table over CAP_WASM_MAX_HOSTS is NOT refused",
       cap_wasm_host(s_big, BIG_N) == ESP_OK);

    /* The hazard this driver exists for: cap_wasm_host() frees the previous
     * (BIG_N-entry) allocation only now, after this call's own
     * wasm_runtime_register_natives() has already succeeded. A build with
     * ASan finds a use-after-free or a double-free here if the ordering is
     * wrong; a plain build at least proves it does not crash. */
    cap_wasm_host_t small2[1] = { { "h_c", CAP_WASM_HOST_S, (void *) dummy } };
    ok("registering a third, different-sized table afterwards still works",
       cap_wasm_host(small2, 1) == ESP_OK);

    ok("a NULL table is still refused, unchanged", cap_wasm_host(NULL, 3) == ESP_ERR_INVALID_ARG);

    printf("%d check(s) failing\n", s_bad);
    return s_bad ? 1 : 0;
}
