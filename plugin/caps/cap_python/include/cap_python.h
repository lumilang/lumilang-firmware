/* The `python` capability: the script of a Python app, run beside its document in MicroPython's embed port. Experimental.
 * Every function here runs on the caller's task, the renderer's; the interpreter runs on its own
 * stack while the caller waits. @req PLG-102 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What an app may rely on, lumilang.version: names.json beside this says which name came with which. @req PLG-209 */
#define CAP_PYTHON_MAJOR 1   /* something an app uses went away, or behaves differently */
#define CAP_PYTHON_MINOR 1   /* something was added: at most one step between two releases */

_Static_assert(CAP_PYTHON_MAJOR == 1, "a 2.x panel refuses apps for 1.x: plug_install_missing_hint() then has to say 'update the app' for them");
_Static_assert(CAP_PYTHON_MAJOR < 10 && CAP_PYTHON_MINOR < 100, "ctrl_caps() holds room for python-9.99");

#define CAP_PYTHON_SOURCE_MAX     16384u   /* a script's bytes; past it the script is refused */
#define CAP_PYTHON_NESTING_MAX       48u   /* parse nodes one inside another; past it a source is not compiled */
#define CAP_PYTHON_HEAP_BYTES     65536u   /* the interpreter's fixed heap, from PSRAM */
#define CAP_PYTHON_START_BUDGET_MS  200u   /* the script's top level */
#define CAP_PYTHON_CALL_BUDGET_MS    20u   /* one on(), every() or on_frame() handler */
#define CAP_PYTHON_STALL_MS          1000u  /* the caller waits this long past a job's budget; then the script is off until restart */
#define CAP_PYTHON_EVERY_MIN_MS      33u   /* every()'s shortest period: past one handler's budget, so a timer leaves the renderer time */
#define CAP_PYTHON_TIMERS_MAX         8u
#define CAP_PYTHON_VERBS_MAX         64u
#define CAP_PYTHON_WRITES_MAX        64u   /* distinct keys one handler sets; no more than the renderer holds (LUMILANG_LOCAL_SCRIPT_KEYS) */
#define CAP_PYTHON_EMITS_MAX          8u   /* emits one handler sends */
#define CAP_PYTHON_KEY_BYTES         32u   /* a key and its NUL */
#define CAP_PYTHON_LITERAL_BYTES     24u   /* a text a get() returns inside cap_python_value_t; a longer one comes through get_text */
#define CAP_PYTHON_LITERAL_MAX       1024u /* a lumilang.set value as JSON text, its NUL apart @req PLG-120 @req PLG-173 */
#define CAP_PYTHON_VERB_BYTES        32u
#define CAP_PYTHON_REPORT_BYTES     192u
_Static_assert(CAP_PYTHON_EVERY_MIN_MS > CAP_PYTHON_CALL_BUDGET_MS, "a timer's handler ends before it is due again");

/* UNREADABLE: present, but an object, an array or a string past CAP_PYTHON_LITERAL_BYTES (the text is then read by get_text). */
typedef enum { CAP_PYTHON_NONE, CAP_PYTHON_NUMBER, CAP_PYTHON_TRUTH, CAP_PYTHON_TEXT, CAP_PYTHON_UNREADABLE } cap_python_kind_t;

typedef struct {
    cap_python_kind_t kind;
    double number;
    bool truth;
    char text[CAP_PYTHON_LITERAL_BYTES];
} cap_python_value_t;

/* What the renderer lends a script. `get` is called while the renderer waits on the interpreter;
 * the others after it returned, on the renderer's task. */
typedef struct {
    bool (*get)(const char *key, cap_python_value_t *out);           /* false: no such key */
    bool (*set)(const char *key, const char *literal);               /* false: refused, said by the host */
    void (*redraw)(void);                                            /* after a handler's sets */
    void (*emit)(const char *verb, const double *value);             /* upstream; value NULL for none */
    uint32_t (*now_ms)(void);
    /* Decoded text into `out` (`room` bytes with its NUL), its length returned; `out` NULL: a bound; -1: not a string; NULL: none past 23. */
    size_t (*get_text)(const char *key, char *out, size_t room);
} cap_python_host_t;

/* The number functions python_math.c takes from LumiLang's lumilang_python_number() (lumilang_value_number.inc); trig in degrees, as LumiLang has it. */
typedef enum {
    CAP_PYTHON_NUMBER_LOG2, CAP_PYTHON_NUMBER_LOG10, CAP_PYTHON_NUMBER_SQRT, CAP_PYTHON_NUMBER_COS, CAP_PYTHON_NUMBER_SIN,
    CAP_PYTHON_NUMBER_TAN, CAP_PYTHON_NUMBER_ASIN, CAP_PYTHON_NUMBER_ACOS, CAP_PYTHON_NUMBER_FLOOR, CAP_PYTHON_NUMBER_CEIL,
    CAP_PYTHON_NUMBER_ABS, CAP_PYTHON_NUMBER_POWER, CAP_PYTHON_NUMBER_ATAN2, CAP_PYTHON_NUMBER_HYPOT,
    CAP_PYTHON_NUMBER_REMAINDER, CAP_PYTHON_NUMBER_COUNT
} cap_python_number_t;

/* From the host's set(), on its task: it had no memory for `key`; the script's next lumilang.set raises MemoryError naming it. */
void cap_python_no_memory(const char *key);

/* The heap and the interpreter's stack, once; false (and said why) when they cannot be had,
 * and then the panel does not announce `python`. */
bool cap_python_up(const cap_python_host_t *host);
bool cap_python_ready(void);
extern const char cap_python_announced[];   /* what follows `python` in the panel's list: ,"python-net" with the session worker, ,"python-1.1" */

/* Compile and run a script's top level; the previous one is stopped first. False: refused or
 * stopped, cap_python_report() says why. */
bool cap_python_start(const char *source, size_t length);
void cap_python_stop(void);
bool cap_python_running(void);

/* The handler on(verb) registered, run; false when there is none or the script stopped. */
bool cap_python_verb(const char *verb);

/* Every every() handler due at `now_ms` run; true while the script has timers. */
bool cap_python_tick(uint32_t now_ms);

/* When the script next wants the renderer: true and `wait_ms` until its earliest every() handler is due (0: due now),
 * false for none; `frame`: an on_frame() handler not yet run asks for a frame. @req PLG-182 */
bool cap_python_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame);

/* The on_frame() handler run before a frame is drawn, told the ms since the frame before; false: none ran. @req PLG-182 */
bool cap_python_frame(uint32_t now_ms);

/* The last refusal, stop or bound met, as the log line said it; "" for none. */
const char *cap_python_report(void);

/* Why the last script started no longer runs: it failed, was stopped or was refused. NULL while it runs, and when it ended
 * by itself or with its document. The capability's, until the next start. @req PLG-190 */
const char *cap_python_over(void);

/* The last CAP_PYTHON_LOG_BYTES a script printed, oldest first, into `out` with its NUL; its length. @req PLG-186 */
#define CAP_PYTHON_LOG_BYTES 1024u
size_t cap_python_log(char *out, size_t room);

/* The network grant of a Python app (PLG-124): a script whose sha256 is `digest` runs on the session's worker with
 * lumilang.http, lumilang.ssdp and the streams; NULL lends none and ends the app. False: this build runs no such app. */
bool cap_python_lend_network(const uint8_t digest[32]);
/* The app whose stored secrets (cap_secret) the script under the network grant may send; NULL for none. @req SEC-67 */
void cap_python_lend_secrets(const char *app);
/* The first secret kept for `app` at or after `*row`, as "<name> to <origin>" and never its value, `*row` then past it; false: no more. @req SEC-67 */
bool cap_python_secret_kept(const char *app, size_t *row, char *out, size_t room);
