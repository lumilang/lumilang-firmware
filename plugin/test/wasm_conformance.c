/* @req PLG-29
 * @req PLG-16
 * @req PLG-38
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
 * usage: wasm_conformance <module.wasm> --kind contract|raw|resource
 *                         [--doc-out FILE] [--verbs "a b c"]
 *                         [--probe fn:a,b=expect] [--trap fn:a,b]
 */
#include <malloc.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The grant every module here runs under for `i2c` and `uart`: the mock bus and loopback port behind them are
 * fake_cap_i2c.c's and fake_cap_uart.c's. @req PLG-104 @req PLG-105 */
#define CAP_GRANT_ID "conformance"
#include "cap_i2c_wasm.h"
#include "cap_time_wasm.h"
#include "cap_uart_wasm.h"
#include "cap_wasm.h"
#include "cap_wasm_async.h"

const cap_i2c_grant_t i2c_grants[] = {{CAP_GRANT_ID, 0, 1, {0x44}}};
const size_t i2c_grant_count = 1;
const cap_uart_grant_t uart_grants[] = {{CAP_GRANT_ID, 0, 115200, 256}};
const size_t uart_grant_count = 1;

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

/* PLG-38's three value-returning shapes, exercised end to end by
 * wasm-caps-probe. What each answers is arbitrary and fixed, so a module
 * that round-trips it correctly proves the shape rather than proving
 * anything about a real capability - cap_time/cap_tcp/cap_wol/cap_keep are
 * the real ones this is standing in for, and porting a plugin against them
 * is out of PLG-38's scope (see requirements/PLG-38.md). */
static int32_t h_probe_i(void)
{
    return 7;
}

static int32_t h_probe_si(const char *s)
{
    return (s && !strcmp(s, "probe")) ? 11 : -1;
}

static const char PROBE_TEXT[] = "hi";   /* 'h'+'i' = 104+105 = 209 */

static int32_t h_probe_buf(char *buf, uint32_t cap)
{
    size_t n = sizeof(PROBE_TEXT) - 1;
    if (n >= cap) n = cap - 1;
    memcpy(buf, PROBE_TEXT, n);
    buf[n] = '\0';
    return (int32_t) n;
}

/* asyncify-probe's one import, and the only entry in this table that waits.
 *
 * It is called twice per wait and the two calls are different halves of one
 * thing: the first has no answer yet and suspends the module instead, the
 * second happens while asyncify is replaying the call stack and returns the
 * answer, which arrives in the module as the value of the original call.
 * `s_wait_declines` is what makes the second pass of check_suspend different
 * from the first, and it is the only difference between them. @req PLG-64 */
static bool     s_wait_declines, s_wait_rewinding;
static uint32_t s_wait_unwind;
static int      s_wait_calls;
static int32_t  s_wait_answer;

static int32_t h_probe_wait(const char *what)
{
    (void) what;
    if (s_wait_rewinding) {
        s_wait_rewinding = false;
        cap_wasm_resumed();
        return s_wait_answer;
    }
    /* Three answers on a cycle, so a fresh instance asked the same question
     * gets the same three - which is what the determinism check needs. */
    s_wait_answer = 101 + (int32_t) (s_wait_calls++ % 3);
    if (!s_wait_declines || !cap_wasm_suspend(s_wait_unwind)) {
        return s_wait_answer;
    }
    return 0;                    /* never read: those frames are unwinding */
}

/* wasm-caps-resource's imports: a task-owned job (cap_wasm_async.h) holding
 * a real malloc'd resource for 50 ms of simulated work - long enough that
 * the "resource" check below can reliably trap the module while the job is
 * still running rather than after it has already finished. */
#define RESOURCE_BYTES 256
static cap_wasm_async_t *s_res_job;

static void res_work(cap_wasm_async_t *job, void *ctx)
{
    (void) ctx;
    usleep(50000);
    cap_wasm_async_done(job, true, "ok");
}

static int32_t h_res_open(void)
{
    void *resource = malloc(RESOURCE_BYTES);
    if (!resource) {
        return 0;
    }
    s_res_job = cap_wasm_async_start(cap_wasm_current_app(), res_work, NULL,
                                     resource, free, 16384);
    if (!s_res_job) {
        free(resource);
        return 0;
    }
    return 1;
}

static int32_t h_res_poll(void)
{
    return cap_wasm_async_poll(s_res_job);
}

static int32_t h_res_result(char *buf, uint32_t cap)
{
    return cap_wasm_async_result(s_res_job, buf, cap);
}

static void h_res_close(void)
{
    cap_wasm_async_close(cap_wasm_current_app(), s_res_job);
    s_res_job = NULL;
}

/* The probe verbs this driver invents, and - for a capability that has wired
 * itself for modules - that capability's own entries, from the same header the
 * shipped shim publishes them from. A module cleared by this floor and then
 * refused on the panel for want of an import is the failure PLG-12's need
 * names; a capability whose module-facing entries are written down once is how
 * that stops being possible for that capability. @req PLG-62 */
static const cap_wasm_host_t HOSTS[] = {
    CAP_TIME_WASM_HOSTS,
    CAP_I2C_WASM_HOSTS,
    CAP_UART_WASM_HOSTS,
    { "plug_refresh", CAP_WASM_HOST_S,   (void *) h_refresh   },
    { "plug_home",    CAP_WASM_HOST_V,   (void *) h_home      },
    { "probe_i",      CAP_WASM_HOST_I,   (void *) h_probe_i   },
    { "probe_si",     CAP_WASM_HOST_SI,  (void *) h_probe_si  },
    { "probe_buf",    CAP_WASM_HOST_BUF, (void *) h_probe_buf },
    { "res_open",     CAP_WASM_HOST_I,   (void *) h_res_open   },
    { "res_poll",     CAP_WASM_HOST_I,   (void *) h_res_poll   },
    { "res_result",   CAP_WASM_HOST_BUF, (void *) h_res_result },
    { "res_close",    CAP_WASM_HOST_V,   (void *) h_res_close  },
    { "probe_wait",   CAP_WASM_HOST_SI | CAP_WASM_BLOCKS, (void *) h_probe_wait },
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

/* What cap_wasm_call_bytes() hands a sink, gathered to compare with the copy
 * cap_wasm_call_text() makes. @req CAP-6 */
typedef struct { char *buf; size_t len, cap; } gather_t;

static bool gather(void *ctx, const char *p, size_t n)
{
    gather_t *g = ctx;
    if (g->len + n >= g->cap) return false;
    memcpy(g->buf + g->len, p, n);
    g->len += n;
    g->buf[g->len] = '\0';
    return true;
}

/* The view read where it lies is the view copied out. */
static bool bytes_match(cap_wasm_app_t *app, const char *doc)
{
    static char buf[CAP_WASM_TEXT_MAX + 1];
    gather_t g = { buf, 0, sizeof buf };
    return cap_wasm_call_bytes(app, "plug_view", gather, &g) && doc && !strcmp(buf, doc);
}

/* --- lifecycle: init -> view -> event -> tick -> stop, on the app "open"
 * already instantiated. */
static void check_lifecycle(cap_wasm_app_t *app, bool contract, const char *doc_out)
{
    if (!contract) {
        skip("lifecycle", "not a contract module - it carries no plug_* exports");
        return;
    }
    bool okc = false;
    int32_t rc = cap_wasm_call_int(app, "plug_init", &okc);
    bool good = okc && rc == 0;
    const char *doc = NULL;
    if (good) {
        doc = cap_wasm_call_text(app, "plug_view");
        good = doc && *doc;
    }
    if (good) good = bytes_match(app, doc);
    if (good) good = cap_wasm_call_with_text(app, "plug_event", "conform.ping");
    if (good) good = cap_wasm_call_void(app, "plug_tick");
    if (good) good = cap_wasm_call_void(app, "plug_stop");
    if (good) {
        ok("lifecycle", "init -> view (%zu bytes, the same read in place) -> event -> tick -> stop, "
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
}

/* --- reopen: a fresh instance after stop+close starts clean. */
static void check_reopen(const uint8_t *img, size_t len, bool contract, const char *verbs)
{
    if (!contract) {
        skip("reopen", "not a contract module");
        return;
    }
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
}

/* --- determinism: the same inputs draw the same answer twice, whether that
 * answer is a contract module's document or a raw module's probed export. */
static void check_determinism(const uint8_t *img, size_t len, bool contract,
                              const char *verbs, const char *probe)
{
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
        return;
    }
    if (!probe) {
        skip("determinism", "the register names no probe for this module");
        return;
    }
    /* A raw module has no document, so what "same inputs, same answer"
     * means for it is the export the register names. */
    char fn[64];
    int32_t a = 0, b = 0, want = 0;
    if (sscanf(probe, "%63[^:]:%d,%d=%d", fn, &a, &b, &want) != 4) {
        bad("determinism", "the register's probe '%s' is not fn:a,b=expect", probe);
        return;
    }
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
/* The module's own trapping export, if the register names one and calling
 * it actually faulted the app. NULL, with *how untouched, if it did not. */
static cap_wasm_app_t *provoke_trap_export(const uint8_t *img, size_t len,
                                           const char *trap_fn, const char **how)
{
    char fn[64];
    int32_t a = 0, b = 0;
    if (!trap_fn || sscanf(trap_fn, "%63[^:]:%d,%d", fn, &a, &b) != 3) return NULL;
    cap_wasm_app_t *t = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    bool o = false;
    cap_wasm_call_i32(t, fn, a, b, &o);
    if (t && cap_wasm_faulted(t)) {
        *how = "the module's own trapping export";
        return t;
    }
    cap_wasm_close(t);
    return NULL;
}

/* Every module's fallback: an operand stack too small for its first call,
 * walked down until the interpreter itself refuses one. Available without
 * asking a plugin author to ship a way to break their own module. */
static cap_wasm_app_t *provoke_trap_stack(const uint8_t *img, size_t len,
                                          bool contract, const char *probe,
                                          const char **how)
{
    char probe_fn[64] = {0};
    if (!contract && probe) sscanf(probe, "%63[^:]", probe_fn);
    const char *first = contract ? ENTRY[0] : probe_fn;
    if (!*first) return NULL;
    for (uint32_t st = 256; st >= 16; st /= 2) {
        cap_wasm_app_t *c = cap_wasm_open(img, len, st, MODULE_HEAP);
        if (!c) continue;
        bool o = false;
        if (contract) cap_wasm_call_int(c, first, &o);
        else          cap_wasm_call_i32(c, first, 0, 0, &o);
        if (cap_wasm_faulted(c)) {
            *how = "an operand stack too small for its first call";
            return c;
        }
        cap_wasm_close(c);
    }
    return NULL;
}

/* What has to be true of a faulted app: every later call refused without
 * reaching the module, and view() answering NULL rather than an empty
 * document. */
static bool trap_left_clean(cap_wasm_app_t *t)
{
    bool clean = true;
    if (cap_wasm_call_text(t, "plug_view") != NULL) clean = false;
    if (cap_wasm_call_void(t, "plug_tick")) clean = false;
    if (cap_wasm_call_void(t, "plug_stop")) clean = false;
    if (cap_wasm_call_with_text(t, "plug_event", "x")) clean = false;
    bool o = false;
    cap_wasm_call_int(t, "plug_init", &o);
    if (o) clean = false;
    if (!cap_wasm_faulted(t)) clean = false;
    return clean;
}

static void check_trap(const uint8_t *img, size_t len, bool contract,
                       const char *probe, const char *trap_fn)
{
    const char *how = NULL;
    cap_wasm_app_t *t = provoke_trap_export(img, len, trap_fn, &how);
    if (!t) t = provoke_trap_stack(img, len, contract, probe, &how);
    if (!t) {
        bad("trap", "no trap could be provoked, so nothing here says what "
                    "happens after one");
        return;
    }
    if (trap_left_clean(t)) {
        ok("trap", "%s faulted the app for good: every later call "
           "refused, view() is NULL and not blank", how);
    } else {
        bad("trap", "after %s the app answered a later call", how);
    }
    cap_wasm_close(t);
}

/* --- ram -------------------------------------------------------------
 *
 * Measured after a warm-up open and close, because the first instantiate
 * of a process fills caches inside the runtime that are not the module's
 * cost and are never given back. What is asserted is the second pair:
 * every byte an open took, a close returns. */
static void check_ram(const uint8_t *img, size_t len, bool contract)
{
    cap_wasm_app_t *warm = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    cap_wasm_close(warm);
    size_t base = live();
    cap_wasm_app_t *m = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    if (!m) {
        bad("ram", "the module would not open a second time");
        return;
    }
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

/* --- resource ----------------------------------------------------
 *
 * PLG-38: a module that opened a native resource through
 * cap_wasm_async.h and then traps must not leak it. do_open() starts a
 * 50 ms task-owned job holding a real malloc'd resource; boom() traps
 * unconditionally and immediately, so the job is still JOB_RUNNING when
 * cap_wasm's fault() runs. Nothing in the module ever calls do_close()
 * and cap_wasm_close(r) is not called until after the check below has
 * already read its verdict - on purpose, so that a pass here can only be
 * fault() releasing the resource, not close()'s own copy of the same
 * release path papering over a fault() that does nothing. live() is the
 * same allocation-counting mechanism the "ram" check above already
 * trusts.
 *
 * The trap releases the resource itself synchronously, but
 * cap_wasm_async.h's own header explains why the job's small bookkeeping
 * struct cannot free itself the same instant: the task is still inside
 * its 50 ms of simulated work, and only it may free a struct it might
 * still touch, the moment it wakes up and finds the job abandoned. So
 * this polls rather than asserting on the first reading - up to twenty
 * times the work delay, which is not "eventually consistent" so much as
 * "asynchronous, on a task this test does not control the scheduling
 * of"; a real leak stays leaked for as long as the check waits and fails
 * exactly the same either way. */
static void check_resource(const uint8_t *img, size_t len)
{
    /* Warmed up first, like the "ram" check above - the first instantiate
     * of a process fills caches inside the runtime that are not this
     * module's cost. */
    cap_wasm_app_t *warm = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    cap_wasm_close(warm);

    /* The baseline this check actually needs: an app open, but with
     * do_open() never called, so its own module/instance memory - live
     * for as long as the app is, whether or not fault() ever runs - does
     * not get counted as part of what a trap "leaked". Comparing against
     * the no-app-at-all baseline instead would report every trap as a
     * multi-kilobyte leak, because the app itself has not been closed
     * yet at the point this check needs to read live() - that is not a
     * smaller mistake, it is the check finding nothing real to say. */
    cap_wasm_app_t *baseline_app = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    size_t open_only = live();
    cap_wasm_close(baseline_app);

    cap_wasm_app_t *r = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    bool opened_ok = false;
    cap_wasm_call_int(r, "do_open", &opened_ok);
    size_t held = live();

    bool trap_ok = true;
    cap_wasm_call_i32(r, "boom", 1, 0, &trap_ok);
    bool trapped = cap_wasm_faulted(r);

    size_t after_fault = live();
    for (int i = 0; after_fault != open_only && i < 20; i++) {
        usleep(50000);
        after_fault = live();
    }

    /* Only now: cleanup for the app itself, no longer part of what is
     * being judged. */
    cap_wasm_close(r);

    if (!opened_ok || held <= open_only) {
        bad("resource", "do_open() did not register a live resource to "
            "leak in the first place (%zu -> %zu bytes over an open app)",
            open_only, held);
    } else if (!trapped) {
        bad("resource", "boom() did not trap - nothing was tested");
    } else if (after_fault != open_only) {
        bad("resource", "a trap while a resource was open leaked %zu "
            "byte(s) over an open-but-idle app, even a second after the "
            "task should have finished and before cap_wasm_close() was "
            "ever called - fault() did not release it",
            after_fault - open_only);
    } else {
        ok("resource", "do_open() held %zu byte(s) over an open app; "
           "trapping mid-flight released them before the app was ever "
           "closed, with no module-side cleanup", held - open_only);
    }
}

/* -------------------------------------------------------------- suspend --
 *
 * A module that waits, run twice from the same instance through the same call
 * sites: once with the verb answering immediately, once with it declining. The
 * two totals have to match, and that is the whole assertion - a mis-scoped
 * asyncify does not trap, it returns a wrong number
 * (research/asyncify-cost.md), so a check that only counted suspensions would
 * pass while being wrong.
 *
 * The four calls here are the four a plugin writes: read the unwind
 * descriptor at open, call the export, ask asyncify_get_state whether it
 * returned or unwound, and asyncify_start_rewind before calling it again.
 * @req PLG-64 */
/* The verdict, split out of check_suspend below so that neither the drive
 * loop nor the judgement has to be read through the other. `got` is what the
 * suspended run answered and `control` what the same code answered with
 * nothing suspended; every other argument is how it got there. */
static void suspend_verdict(cap_wasm_app_t *app, int suspensions, int answered,
                            int32_t got, int32_t control)
{
    if (got != control) {
        bad("suspend", "suspended %d time(s) and answered %d where the same "
            "code unsuspended answers %d - locals did not survive",
            suspensions, (int) got, (int) control);
        return;
    }
    if (suspensions == 0) {
        bad("suspend", "answered %d without ever suspending: the module was "
            "built without --asyncify, or the scope does not cover the "
            "callers of probe_wait", (int) got);
        return;
    }
    if (answered != suspensions) {
        bad("suspend", "another export answered %d of %d times while the "
            "module was suspended; a suspended instance is supposed to stay "
            "callable", answered, suspensions);
        return;
    }
    bool uok = false;
    int32_t used = cap_wasm_call_int(app, "probe_unwind_used", &uok);
    ok("suspend", "suspended %d time(s) and answered %d, the same as the "
       "unsuspended run of the same code; another export answered every time "
       "it was asked while suspended; the unwind buffer reached %d byte(s)",
       suspensions, (int) got, uok ? (int) used : -1);
}

/* -------------------------------------------------------------- suspend --
 *
 * A module that waits, run twice from the same instance through the same call
 * sites: once with the verb answering immediately, once with it declining.
 * The two totals have to match, and that is the assertion - a mis-scoped
 * asyncify does not trap, it returns a wrong number
 * (research/asyncify-cost.md), so a check that only counted suspensions would
 * pass while being wrong.
 *
 * The four calls here are the four a plugin writes: read the unwind
 * descriptor at open, call the export, ask asyncify_get_state whether it
 * returned or unwound, and asyncify_start_rewind before calling it again.
 * @req PLG-64 */
static void check_suspend(const uint8_t *img, size_t len)
{
    cap_wasm_app_t *app = cap_wasm_open(img, len, MODULE_STACK, MODULE_HEAP);
    if (!app) {
        bad("suspend", "the module did not open");
        return;
    }
    bool rc = false;
    uint32_t data = (uint32_t) cap_wasm_call_int(app, "probe_unwind_data", &rc);
    s_wait_declines = false;
    s_wait_calls = 0;
    int32_t control = cap_wasm_call_i32(app, "probe_hello", 2, 3, &rc);
    if (!rc || !data) {
        bad("suspend", "the module published no unwind buffer, or would not "
                       "run with nothing suspended");
        cap_wasm_close(app);
        return;
    }

    s_wait_declines = true;
    s_wait_unwind = data;
    s_wait_calls = 0;
    int suspensions = 0, answered = 0;
    int32_t got = 0;
    bool finished = false;
    /* Bounded rather than while(true): a module that neither finishes nor
     * suspends would otherwise hang the suite instead of failing it. */
    for (int guard = 0; guard < 16 && !finished; guard++) {
        bool sok = false;
        got = cap_wasm_call_i32(app, "probe_hello", 2, 3, &rc);
        finished = !rc
            || cap_wasm_call_int(app, "asyncify_get_state", &sok) != 1 || !sok;
        if (finished) {
            break;
        }
        cap_wasm_call_void(app, "asyncify_stop_unwind");
        suspensions++;
        /* The point of the exercise: the instance is logically blocked and
         * still answers. */
        bool lok = false;
        answered += cap_wasm_call_int(app, "probe_live", &lok) == 4242 && lok;
        cap_wasm_call_i32(app, "asyncify_start_rewind", (int32_t) data, 0, &rc);
        s_wait_rewinding = rc;
        finished = !rc;
    }
    s_wait_declines = false;
    if (rc) {
        suspend_verdict(app, suspensions, answered, got, control);
    } else {
        bad("suspend", "the module neither finished nor suspended cleanly "
                       "after %d suspension(s)", suspensions);
    }
    cap_wasm_close(app);
}

/* The checks gated on one `kind`, so main() carries the argument parsing and
 * the floor every module gets and not this as well. */
static void check_by_kind(const char *kind, const uint8_t *img, size_t len)
{
    if (!strcmp(kind, "resource")) {
        check_resource(img, len);
    } else if (!strcmp(kind, "suspend")) {
        check_suspend(img, len);
    }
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

    check_lifecycle(app, contract, doc_out);
    cap_wasm_close(app);

    check_reopen(img, len, contract, verbs);
    check_determinism(img, len, contract, verbs, probe);
    check_trap(img, len, contract, probe, trap_fn);
    check_ram(img, len, contract);

    check_by_kind(kind, img, len);

    printf("\n%d passed, %d failed\n", s_pass, s_fail);
    free(img);
    return s_fail ? 1 : 0;
}
