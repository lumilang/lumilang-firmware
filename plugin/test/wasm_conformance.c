/* @req PLG-29
 * @req PLG-16
 *
 * The floor every plugin module has to clear, applied to one module.
 *
 * This driver knows nothing about any particular plugin. It is handed a .wasm
 * file and the two things that differ between modules - whether it carries the
 * plugin contract, and what to poke at it - and asks the same questions of all
 * of them. That is the point: a per-plugin test says what its author thought
 * to check, and the six things below are what nobody may skip. The register is
 * plugin/test/test_wasm_conformance.py, one line per plugin, and it is what
 * runs this.
 *
 * It talks to the module only through cap_wasm.h, the same ten functions the
 * panel's shims use, backed on the host by plugin/host/real/real_cap_wasm.c
 * and the same WAMR classic interpreter the device runs. Nothing here reaches
 * into WAMR directly, because a check that needed more than the capability
 * offers would be checking something a plugin cannot do.
 *
 * usage: wasm_conformance <module.wasm> --kind contract|raw
 *                         [--doc-out FILE] [--verbs "a b c"]
 *                         [--probe fn:a,b=expect] [--trap fn:a,b]
 */
#include <malloc.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_wasm.h"

/* What the plugin contract is, by agreed name, in the order the runtime calls
 * them. PLUG_API_ENTRY_POINTS is 5 and plugin/test/test_boundaries.py is what
 * stops that number moving quietly; this list is the module-side spelling of
 * the same five. */
static const char *ENTRY[] = { "plug_init", "plug_view", "plug_event",
                               "plug_stop", "plug_tick" };
#define N_ENTRY ((int) (sizeof(ENTRY) / sizeof(ENTRY[0])))

/* The module's own numbers, taken from the shim that ships it:
 * calculator_wasm.c opens with an 8 KiB stack and no heap, and a module needs
 * no heap of its own because a string travelling inwards lands in a buffer the
 * module supplies. */
#define MODULE_STACK 8192
#define MODULE_HEAP  0

static int s_pass, s_fail;

static void ok(const char *name, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("ok   %-12s ", name);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_pass++;
}

static void bad(const char *name, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL %-12s ", name);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    s_fail++;
}

static void skip(const char *name, const char *why)
{
    printf("n/a  %-12s %s\n", name, why);
}

/* ------------------------------------------------------------ the imports
 *
 * Exactly what a plugin module may reach: the two host functions the contract
 * defines, plus cap_wasm_text, which the capability publishes itself. A module
 * importing anything else does not degrade - it fails to instantiate, and the
 * `open` check below is where that shows up. */
static int s_refresh_calls, s_home_calls;
static char s_last_state[4096];

static void h_refresh(const char *state)
{
    s_refresh_calls++;
    snprintf(s_last_state, sizeof(s_last_state), "%s", state ? state : "");
}

static void h_home(void) { s_home_calls++; }

static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) h_refresh },
    { "plug_home",    CAP_WASM_HOST_V, (void *) h_home    },
};

/* --------------------------------------------------------------- the file */

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    uint8_t *b = malloc((size_t) n);
    if (b && fread(b, 1, (size_t) n, f) != (size_t) n) { free(b); b = NULL; }
    fclose(f);
    if (b) *len = (size_t) n;
    return b;
}

/* Live bytes, counted rather than asked for.
 *
 * The obvious way to ask "did closing the app return what opening it took" is
 * glibc's mallinfo2().uordblks, and it is wrong here by exactly the amount
 * that matters. Measured on 2026-09-02: the wasm-add module, opened and closed
 * in a loop, reported +64 bytes every cycle and 0 when the same six WAMR calls
 * were made directly - the 64 is a 78-byte chunk sitting in malloc's per-thread
 * cache, which uordblks counts as allocated because it has not been
 * consolidated. A check that cannot tell that from a leak is a check that
 * either cries wolf or is switched off.
 *
 * So the driver counts. --wrap on the link line (see harness.py's
 * conform_driver) routes every malloc, calloc, realloc and free in this
 * program, in real_cap_wasm.c and inside WAMR through these four, and
 * malloc_usable_size makes the two directions the same number. libc's own
 * internal allocations are not wrapped and are not wanted: what is being
 * measured is what the runtime took, which is what
 * esp_get_free_heap_size() measures on the device in test_qemu.py.
 *
 * Nothing here may use a libc function that allocates and hands the pointer
 * back for us to free - strdup is the one that catches people - because the
 * malloc would be libc's and the free would be counted. */
static size_t s_live;

void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);

void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p) s_live += malloc_usable_size(p);
    return p;
}

void *__wrap_calloc(size_t n, size_t m)
{
    void *p = __real_calloc(n, m);
    if (p) s_live += malloc_usable_size(p);
    return p;
}

void *__wrap_realloc(void *p, size_t n)
{
    size_t was = p ? malloc_usable_size(p) : 0;
    void *q = __real_realloc(p, n);
    if (q) s_live += malloc_usable_size(q) - was;
    return q;
}

void __wrap_free(void *p)
{
    if (p) s_live -= malloc_usable_size(p);
    __real_free(p);
}

static size_t live(void) { return s_live; }

/* ---------------------------------------------------------- the six checks */

/* A document is the module's answer, and two of them have to be compared
 * byte for byte rather than "about the same": a view that differs by a digit
 * between two identical runs is a plugin whose screen is not a function of its
 * input, and there is no smaller way to say that. */
static char *dup_doc(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *out = malloc(n);
    if (out) memcpy(out, s, n);
    return out;
}

static bool run_verbs(cap_wasm_app_t *app, const char *verbs)
{
    if (!verbs || !*verbs) return true;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", verbs);
    for (char *tok = strtok(buf, " "); tok; tok = strtok(NULL, " ")) {
        if (!cap_wasm_call_with_text(app, "plug_event", tok)) return false;
    }
    return true;
}

/* One full lifecycle on a fresh instance, returning the document it drew.
 * Caller frees. NULL if anything in the sequence was refused. */
static char *lifecycle(const uint8_t *img, size_t len, const char *verbs,
                       const char **why)
{
    cap_wasm_app_t *app = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    if (!app) { *why = "the module would not open"; return NULL; }
    bool okc = false;
    int32_t rc = cap_wasm_call_int(app, "plug_init", &okc);
    if (!okc || rc != 0) {
        *why = "plug_init did not answer 0";
        cap_wasm_close(app);
        return NULL;
    }
    if (!cap_wasm_call_void(app, "plug_tick")) {
        *why = "plug_tick was refused";
        cap_wasm_close(app);
        return NULL;
    }
    if (!run_verbs(app, verbs)) {
        *why = "plug_event was refused";
        cap_wasm_close(app);
        return NULL;
    }
    const char *doc = cap_wasm_call_text(app, "plug_view");
    char *out = dup_doc(doc);
    if (!out) *why = "plug_view returned no document";
    if (!cap_wasm_call_void(app, "plug_stop")) {
        free(out);
        *why = "plug_stop was refused";
        out = NULL;
    }
    cap_wasm_close(app);
    return out;
}

int main(int argc, char **argv)
{
    const char *path = NULL, *kind = "contract", *doc_out = NULL;
    const char *verbs = NULL, *probe = NULL, *trap_fn = NULL;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--kind") && i + 1 < argc)        kind = argv[++i];
        else if (!strcmp(a, "--doc-out") && i + 1 < argc) doc_out = argv[++i];
        else if (!strcmp(a, "--verbs") && i + 1 < argc)   verbs = argv[++i];
        else if (!strcmp(a, "--probe") && i + 1 < argc)   probe = argv[++i];
        else if (!strcmp(a, "--trap") && i + 1 < argc)    trap_fn = argv[++i];
        else if (a[0] != '-')                            path = a;
        else { fprintf(stderr, "unknown option %s\n", a); return 2; }
    }
    if (!path) { fprintf(stderr, "usage: wasm_conformance <module.wasm> ...\n"); return 2; }

    size_t len = 0;
    uint8_t *img = slurp(path, &len);
    if (!img) { fprintf(stderr, "cannot read %s\n", path); return 2; }

    if (cap_wasm_up() != ESP_OK) { fprintf(stderr, "the runtime is not up\n"); return 2; }
    if (cap_wasm_host(HOSTS, sizeof(HOSTS) / sizeof(HOSTS[0])) != ESP_OK) {
        fprintf(stderr, "the import table was refused\n");
        return 2;
    }
    bool contract = !strcmp(kind, "contract");

    /* --- open ---------------------------------------------------------- */
    cap_wasm_app_t *app = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    if (!app) {
        bad("open", "the module did not load, instantiate or fit "
                    "(%zu bytes, %d byte stack, no heap)", len, MODULE_STACK);
        printf("\n%d passed, %d failed\n", s_pass, s_fail);
        return 1;
    }
    ok("open", "%zu bytes loaded and instantiated with a %d byte stack",
       len, MODULE_STACK);

    /* --- lifecycle ------------------------------------------------------ */
    if (contract) {
        bool okc = false;
        int32_t rc = cap_wasm_call_int(app, "plug_init", &okc);
        bool good = okc && rc == 0;
        const char *doc = NULL;
        if (good) {
            doc = cap_wasm_call_text(app, "plug_view");
            good = doc && *doc;
        }
        if (good) good = cap_wasm_call_with_text(app, "plug_event", "conform.ping");
        if (good) good = cap_wasm_call_void(app, "plug_tick");
        if (good) good = cap_wasm_call_void(app, "plug_stop");
        if (good) {
            ok("lifecycle", "init -> view (%zu bytes) -> event -> tick -> stop, "
               "and an unknown verb was tolerated", doc ? strlen(doc) : 0);
        } else {
            bad("lifecycle", "the five entry points did not run in order "
                "(init ok=%d rc=%ld, view=%s)", (int) okc, (long) rc,
                doc ? "yes" : "no");
        }
        if (doc_out && doc) {
            FILE *f = fopen(doc_out, "w");
            if (f) { fputs(doc, f); fclose(f); }
        }
    } else {
        skip("lifecycle", "not a contract module - it carries no plug_* exports");
    }
    cap_wasm_close(app);

    /* --- reopen --------------------------------------------------------- */
    if (contract) {
        const char *why1 = "", *why2 = "";
        char *first = lifecycle(img, len, verbs, &why1);
        char *second = lifecycle(img, len, verbs, &why2);
        if (!first || !second) {
            bad("reopen", "a second open after stop did not run: %s",
                first ? why2 : why1);
        } else if (strcmp(first, second) != 0) {
            bad("reopen", "the second instance drew a different document "
                "(%zu vs %zu bytes) - state outlived stop()",
                strlen(first), strlen(second));
        } else {
            ok("reopen", "after stop and close, a new instance draws the same "
               "%zu bytes - it starts clean", strlen(first));
        }
        free(first);
        free(second);
    } else {
        skip("reopen", "not a contract module");
    }

    /* --- determinism ---------------------------------------------------- */
    if (contract) {
        const char *why = "";
        char *a1 = lifecycle(img, len, verbs, &why);
        char *a2 = lifecycle(img, len, verbs, &why);
        if (a1 && a2 && !strcmp(a1, a2)) {
            ok("determinism", "the same %d verb(s) produced the same document twice",
               verbs && *verbs ? 1 : 0);
        } else {
            bad("determinism", "the same input produced two documents");
        }
        free(a1);
        free(a2);
    } else if (probe) {
        /* A raw module has no document, so what "same inputs, same answer"
         * means for it is the export the register names. */
        char fn[64];
        int32_t a = 0, b = 0, want = 0;
        if (sscanf(probe, "%63[^:]:%d,%d=%d", fn, &a, &b, &want) != 4) {
            bad("determinism", "the register's probe '%s' is not fn:a,b=expect", probe);
        } else {
            cap_wasm_app_t *p1 = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
            cap_wasm_app_t *p2 = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
            bool o1 = false, o2 = false;
            int32_t r1 = cap_wasm_call_i32(p1, fn, a, b, &o1);
            int32_t r2 = cap_wasm_call_i32(p2, fn, a, b, &o2);
            if (o1 && o2 && r1 == want && r2 == want) {
                ok("determinism", "%s(%d,%d) = %d in two instances", fn, a, b, (int) r1);
            } else {
                bad("determinism", "%s(%d,%d) gave %ld and %ld, wanted %d",
                    fn, a, b, (long) r1, (long) r2, want);
            }
            cap_wasm_close(p1);
            cap_wasm_close(p2);
        }
    } else {
        skip("determinism", "the register names no probe for this module");
    }

    /* --- trap ------------------------------------------------------------
     *
     * PLG-16 and DEV-9: a module that traps is finished, and the panel is not.
     * What has to be true afterwards is that every later call is refused
     * without reaching the module, that cap_wasm_faulted() says so, and that
     * view() answers NULL rather than an empty document - a shim can put a
     * note on the screen when it is told the app is gone, and cannot when it
     * is handed a document with nothing in it.
     *
     * Two ways to provoke one. A module the register says has a trapping
     * export gets called on it, which is a real WebAssembly trap from the
     * module's own code. Everything else is opened with an operand stack too
     * small for its first call, which raises "wasm operand stack overflow"
     * from inside the interpreter - the one refusal the fake explicitly
     * cannot model, and available for every module without asking a plugin
     * author to ship a way to break it. The stack is walked down rather than
     * guessed, because how much a module's first call needs is the module's
     * business. */
    {
        cap_wasm_app_t *t = NULL;
        const char *how = NULL;
        if (trap_fn) {
            char fn[64];
            int32_t a = 0, b = 0;
            if (sscanf(trap_fn, "%63[^:]:%d,%d", fn, &a, &b) == 3) {
                t = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
                bool o = false;
                cap_wasm_call_i32(t, fn, a, b, &o);
                if (t && cap_wasm_faulted(t)) how = "the module's own trapping export";
                else { cap_wasm_close(t); t = NULL; }
            }
        }
        char probe_fn[64] = {0};
        if (!contract && probe) sscanf(probe, "%63[^:]", probe_fn);
        const char *first = contract ? ENTRY[0] : probe_fn;
        for (uint32_t st = 256; !t && *first && st >= 16; st /= 2) {
            cap_wasm_app_t *c = cap_wasm_open(img, len, st, MODULE_HEAP);
            if (!c) continue;
            bool o = false;
            if (contract) cap_wasm_call_int(c, first, &o);
            else          cap_wasm_call_i32(c, first, 0, 0, &o);
            if (cap_wasm_faulted(c)) { t = c; how = "an operand stack too small for its first call"; }
            else cap_wasm_close(c);
        }
        if (!t) {
            bad("trap", "no trap could be provoked, so nothing here says what "
                        "happens after one");
        } else {
            bool clean = true;
            if (cap_wasm_call_text(t, "plug_view") != NULL) clean = false;
            if (cap_wasm_call_void(t, "plug_tick")) clean = false;
            if (cap_wasm_call_void(t, "plug_stop")) clean = false;
            if (cap_wasm_call_with_text(t, "plug_event", "x")) clean = false;
            bool o = false;
            cap_wasm_call_int(t, "plug_init", &o);
            if (o) clean = false;
            if (!cap_wasm_faulted(t)) clean = false;
            if (clean) {
                ok("trap", "%s faulted the app for good: every later call "
                   "refused, view() is NULL and not blank", how);
            } else {
                bad("trap", "after %s the app answered a later call", how);
            }
            cap_wasm_close(t);
        }
    }

    /* --- ram -------------------------------------------------------------
     *
     * Measured after a warm-up open and close, because the first instantiate
     * of a process fills caches inside the runtime that are not the module's
     * cost and are never given back. What is asserted is the second pair:
     * every byte an open took, a close returns. */
    {
        cap_wasm_app_t *warm = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
        cap_wasm_close(warm);
        size_t base = live();
        cap_wasm_app_t *m = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
        if (!m) {
            bad("ram", "the module would not open a second time");
        } else {
            size_t open_bytes = live() - base;
            /* A document is copied into a buffer the app owns and holds until
             * the close, so a view is part of what an open costs. */
            if (contract) cap_wasm_call_text(m, "plug_view");
            size_t held = live() - base;
            (void) held;
            cap_wasm_close(m);
            size_t after = live();
            if (after == base) {
                if (contract)
                    ok("ram", "open costs %zu bytes, %zu with a document held; "
                       "close returns every one", open_bytes, held);
                else
                    ok("ram", "open costs %zu bytes; close returns every one",
                       open_bytes);
            } else {
                bad("ram", "open cost %zu bytes and close left %zu of them "
                    "behind", open_bytes, after - base);
            }
        }
    }

    printf("\n%d passed, %d failed\n", s_pass, s_fail);
    free(img);
    return s_fail ? 1 : 0;
}
