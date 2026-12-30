/* MicroPython's configuration for cap_python: the compiler, floats and `math`, nothing that reaches
 * a file, the network or the machine. genembed.py's qstr scan and every compile read this one file.
 * @req PLG-102 */
#include <port/mpconfigport_common.h>

#define MICROPY_CONFIG_ROM_LEVEL                (MICROPY_CONFIG_ROM_LEVEL_MINIMUM)

#define MICROPY_ENABLE_COMPILER                 (1)
#define MICROPY_ENABLE_GC                       (1)
#define MICROPY_ENABLE_SOURCE_LINE              (1)
#define MICROPY_ERROR_REPORTING                 (MICROPY_ERROR_REPORTING_NORMAL)
#define MICROPY_FLOAT_IMPL                      (MICROPY_FLOAT_IMPL_FLOAT)
#define MICROPY_PY_BUILTINS_COMPLEX             (0)
#define MICROPY_PY_BUILTINS_EVAL_EXEC           (0)   /* @req DEV-49: off in dev images too, or a script proven in a session fails as an app */
#define MICROPY_PY_MATH                         (0)   /* @req PLG-176: python_math.c is `math`, over LumiLang's number functions */
#define MICROPY_PY_MATH_CONSTANTS               (1)   /* @req PLG-176: tau, inf and nan, which python_math.c lists */
#define MICROPY_PY_BUILTINS_MIN_MAX             (1)
#define MICROPY_PY_BUILTINS_SLICE               (1)   /* @req PLG-117: the one builtin above the minimum an app needed */
#define MICROPY_PY_FSTRINGS                     (1)   /* @req PLG-122 */
#define MICROPY_BUILTIN_METHOD_CHECK_SELF_ARG   (1)   /* @req PLG-171: a wrong-type self raises TypeError, not an assert that stops the run */
#define MICROPY_PY_BUILTINS_DICT_FROMKEYS       (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_STR_OP_MODULO       (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_STR_COUNT           (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_STR_PARTITION       (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_STR_SPLITLINES      (1)   /* @req PLG-171 */
#define MICROPY_PY_ERRNO                        (1)   /* @req PLG-171 */
#define MICROPY_CPYTHON_COMPAT                  (1)   /* @req PLG-171 */
#define MICROPY_PY_STRUCT                       (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_REVERSED            (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_ENUMERATE           (1)   /* @req PLG-171 */
#define MICROPY_PY_BUILTINS_STR_UNICODE         (1)   /* @req PLG-183: len, index and slice count characters, as CPython */
#define MICROPY_PY_BUILTINS_DIR                 (1)   /* @req PLG-102: off at the minimum level since v1.29; scripts had it */
#define MICROPY_PY_GC                           (0)
#define MICROPY_PY_SYS                          (0)
#define MICROPY_PY_IO                           (0)
#define MICROPY_PY_MICROPYTHON                  (0)
#define MICROPY_ENABLE_EXTERNAL_IMPORT          (0)
#define MICROPY_STACK_CHECK                     (1)
#define MICROPY_ENABLE_VM_ABORT                 (1)
#define MICROPY_PY_BUILTINS_HELP                (0)

#if PANEL_DEV_PYTHON && !defined(CAP_PYTHON_SESSION)
#define CAP_PYTHON_SESSION 1   /* a dev session runs on the app session's worker */
#endif

/* The budget (cap_python.c): every 64th branch or return asks the clock. */
#define MICROPY_VM_HOOK_COUNT                   (64)
#define MICROPY_VM_HOOK_INIT                    static unsigned int vm_hook_divisor = MICROPY_VM_HOOK_COUNT;
#define MICROPY_VM_HOOK_POLL                    if (--vm_hook_divisor == 0) { \
        vm_hook_divisor = MICROPY_VM_HOOK_COUNT; \
        python_budget_poll(); \
}
#define MICROPY_VM_HOOK_LOOP                    MICROPY_VM_HOOK_POLL
#if CAP_PYTHON_SESSION
/* A lambda under map() returns and never branches, so what its poll raised (python_dev_step_overran) leaves with it here. @req PLG-191 */
#define MICROPY_VM_HOOK_RETURN                  if (--vm_hook_divisor == 0) { \
        vm_hook_divisor = MICROPY_VM_HOOK_COUNT; \
        python_budget_poll(); \
        if (MP_STATE_MAIN_THREAD(mp_pending_exception) != MP_OBJ_NULL) { \
            code_state->state[0] = MP_STATE_MAIN_THREAD(mp_pending_exception); \
            MP_STATE_MAIN_THREAD(mp_pending_exception) = MP_OBJ_NULL; \
            FRAME_LEAVE(); \
            return MP_VM_RETURN_EXCEPTION; \
        } \
}
#else
#define MICROPY_VM_HOOK_RETURN                  MICROPY_VM_HOOK_POLL
#endif
void python_budget_poll(void);
/* A document's print() and tracebacks go to the console and cap_python_log() (cap_python.c). @req PLG-186 */
#include <stddef.h>
void python_document_print(const char *text, size_t length);
#if CAP_PYTHON_SESSION

/* A session's print() and tracebacks go to the dev ring or an app's log (python_dev_vm.c); a document's to the log. */
void python_dev_print(const char *text, size_t length);
#define MP_PLAT_PRINT_STRN(str, len) python_dev_print(str, len)
#define MICROPY_ENABLE_FINALISER                (1)   /* a Response the script drops gives its transfer back (python_dev_http.c) */
/* `await` for an app (python_dev_async.c): MicroPython's scheduler in C, its Python half frozen (freeze_asyncio.py). @req PLG-191 */
#define MICROPY_PY_ASYNC_AWAIT                  (1)
#define MICROPY_PY_ASYNCIO                      (1)
#define MICROPY_PY_TIME_TICKS_PERIOD            (0x40000000)   /* a panel's small int, on a 64-bit host too */
#define MICROPY_MODULE_FROZEN_MPY               (1)
#define MICROPY_QSTR_EXTRA_POOL                 mp_qstr_frozen_const_pool
#if !defined(__LP64__)   /* a 64-bit host's small int holds as much, and objint_longlong.c is for 32-bit words */
#define MICROPY_LONGINT_IMPL                    (MICROPY_LONGINT_IMPL_LONGLONG)   /* Unix seconds are past a panel's small int */
#endif
#define mp_builtin___import__                   python_import   /* py/builtin.h's hook: asyncio, time and calendar in a session only */
#else
#define MP_PLAT_PRINT_STRN(str, len) python_document_print(str, len)
#endif

#if defined(__xtensa__) || defined(__riscv) || defined(__wasm__)
/* No register scanner for these in gchelper_generic.c; setjmp spills them onto the scanned stack (wasm collects without it). */
#define MICROPY_GCREGS_SETJMP                   (1)
/* nlrxtensa.c's `j nlr_push_tail` cannot reach across this image's flash: setjmp has no range. */
#define MICROPY_NLR_SETJMP                      (1)
#endif
