/*
 * The calculator, as a WebAssembly module.
 *
 * This is calculator.c's logic and nothing else. It is deliberately a
 * transcription rather than an improvement: the point of the first port is
 * that the module is indistinguishable from the plugin it replaces, so every
 * place this could be written better is a place it would stop being evidence.
 * The arithmetic, the eight-digit cap, the divide-by-zero message and the
 * any-key-clears-the-error rule are the originals, line for line.
 *
 * What is different is everything around the logic, and that is the part
 * worth reading.
 *
 * It is built with -nostdlib for wasm32, so there is no libc here and none in
 * the image: no real snprintf, no strcmp, no malloc. Linking wasi-libc would
 * make the module import wasi_snapshot_preview1 functions the panel does not
 * implement and would not want to. eq/eqn are still hand-rolled for that
 * reason (#565); redraw()'s formatting is not, any more - third_party/printf
 * (vendored, #565) is a real snprintf that is verified zero-import here: it
 * never calls _putchar (only its printf()/vprintf() path would, and wasm-ld
 * drops that path since only snprintf_ is reached), so linking it costs the
 * import table nothing, unlike wasi-libc's snprintf. Float/exponential/
 * long-long support is compiled out - this module's one signed long needs
 * none of it. With -nostdlib the import list is exactly the two host
 * functions declared below, which is a number a test can count.
 *
 * The five exports are the plugin contract, by agreed name. Strings cross as
 * (offset, length): plug_view returns both halves packed into one i64 because
 * a single return value needs no scratch buffer in either direction, and
 * plug_event receives a pointer and a length that the host wrote into this
 * module's own heap. Neither side ever holds the other's address for longer
 * than a call.
 */
/* @req PLG-12 */
/* @req PLG-2 */
#include "calc_doc.h"
#include "third_party/printf/printf.h"

/* ------------------------------------------------------------- the imports
 *
 * The entire outward surface. `env` is the module name clang gives an
 * undeclared import and the name cap_wasm registers under. */
__attribute__((import_module("env"), import_name("plug_refresh")))
extern void host_refresh(const char *state_json);

__attribute__((import_module("env"), import_name("plug_home")))
extern void host_home(void);

/* Supplied by the runtime rather than by the panel, and the only way a string
 * gets in. The buffer is this module's, so the host never writes into memory
 * it chose - it fills one we named, after WAMR has checked it is ours. */
__attribute__((import_module("env"), import_name("cap_wasm_text")))
extern int host_text(char *buf, int cap);

/* ------------------------------------------------------- the missing libc */

static int eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int eqn(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

/* ------------------------------------------------------------- the plugin */

static long s_acc;              /* the left-hand side, once an op is held */
static long s_cur;              /* what the keypad is building */
static char s_op;               /* the pending operator, 0 for none */
static int  s_fresh = 1;        /* next digit starts a new number */
static int  s_error;            /* division by zero, until cleared */
static int  s_painted;          /* has the readout been drawn this open */

static char s_state[64];

static void redraw(void)
{
    if (s_error) {
        snprintf_(s_state, sizeof s_state, "{\"readout\":\"cannot divide by 0\"}");
    } else {
        /* Not `"%ld", s_cur`: third_party/printf negates a negative value as
         * `0 - value` (printf.c's %d/%ld path), undefined behavior in C for
         * LONG_MIN - reachable here, since settle()'s multiply is unguarded
         * the same way calculator.c's always was. put_long, what this
         * replaced, used `-(v+1)+1UL` for exactly this reason. Recovering
         * the magnitude with unsigned negation first sidesteps the signed
         * overflow instead of patching the vendored source. */
        int neg = s_cur < 0;
        unsigned long mag = neg ? 0UL - (unsigned long) s_cur
                                 : (unsigned long) s_cur;
        if (neg) snprintf_(s_state, sizeof s_state, "{\"readout\":\"-%lu\"}", mag);
        else     snprintf_(s_state, sizeof s_state, "{\"readout\":\"%lu\"}", mag);
    }
    host_refresh(s_state);
}

static void settle(void)
{
    if (!s_op) { s_acc = s_cur; return; }
    switch (s_op) {
    case '+': s_acc += s_cur; break;
    case '-': s_acc -= s_cur; break;
    case '*': s_acc *= s_cur; break;
    case '/':
        if (s_cur == 0) { s_error = 1; s_acc = 0; break; }
        s_acc /= s_cur;
        break;
    default: break;
    }
    s_cur = s_acc;
}

static void reset(void)
{
    s_acc = 0; s_cur = 0; s_op = 0; s_fresh = 1; s_error = 0; s_painted = 0;
}

/* --------------------------------------------------------- the five exports */

__attribute__((export_name("plug_init")))
int plug_init(void)
{
    reset();
    return 0;                    /* ESP_OK, as an integer the host understands */
}

/* Offset in the high half, length in the low. The document is a constant in
 * this module's data segment, so the offset is stable for the life of the
 * instance - but the host copies it out anyway, because it cannot know that
 * and must not assume it. */
__attribute__((export_name("plug_view")))
unsigned long long plug_view(void)
{
    unsigned int off = (unsigned int) (unsigned long) CALC_DOC;
    unsigned int len = (unsigned int) (sizeof(CALC_DOC) - 1);
    return ((unsigned long long) off << 32) | (unsigned long long) len;
}

/* Takes nothing and fetches instead. A verb is at most a few characters -
 * "op.+", "d.7", "clear" - so 32 bytes is generous and a longer one is
 * truncated rather than refused, which matches what the host would have done
 * with a buffer of its own. */
__attribute__((export_name("plug_event")))
void plug_event(void)
{
    char verb[32];
    if (host_text(verb, (int) sizeof verb) <= 0) return;

    if (eq(verb, "home")) { host_home(); return; }

    if (eq(verb, "clear")) { reset(); redraw(); return; }

    if (s_error) reset();

    if (eqn(verb, "d.", 2) && verb[2] >= '0' && verb[2] <= '9') {
        long d = verb[2] - '0';
        if (s_fresh) { s_cur = d; s_fresh = 0; }
        /* The bound is on what the next digit would make, not on what is
         * already there - see calculator.c, where the difference between this
         * and `s_cur < 99999999L` was a readout that ran to nine digits for
         * 1 and stopped at eight for 9. Transcribing the pre-fix version here
         * is exactly the divergence the conformance run is for, and it is how
         * this line came to be corrected. */
        else if (s_cur < 10000000L) s_cur = s_cur * 10 + d;
        redraw();
        return;
    }

    if (eqn(verb, "op.", 3) && verb[3]) {
        settle(); s_op = verb[3]; s_fresh = 1; redraw();
        return;
    }

    if (eq(verb, "eq")) { settle(); s_op = 0; s_fresh = 1; redraw(); }
}

__attribute__((export_name("plug_stop")))
void plug_stop(void) { reset(); }

__attribute__((export_name("plug_tick")))
void plug_tick(void)
{
    if (!s_painted) { s_painted = 1; redraw(); }
}
