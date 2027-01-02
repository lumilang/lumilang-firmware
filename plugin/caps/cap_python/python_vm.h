/* The interpreter half of cap_python: MicroPython-facing and platform-free, so the qstr scan reads it
 * (genembed.py) and a host test runs it. cap_python.c is the other half. One `lumilang` core serves the document's
 * interpreter and the session's (python_dev_vm.c); a route says where its calls go. @req PLG-102 @req PLG-124 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_python.h"
#include "py/nlr.h"
#include "py/obj.h"

/* Measured at -Os: mp_compile() takes under 950 B and 192 B a node (`try`, S3 and P4); remeasure on a MicroPython bump. */
#define PYTHON_COMPILE_BASE_BYTES  1024u
#define PYTHON_COMPILE_NODE_BYTES   224u

#define PYTHON_NO_MEMORY "no memory"   /* a writer's refusal that starts so raises MemoryError */
/* The key the host's set() last had no memory for, taken once; false: none. The renderer's task. */
bool python_no_memory_take(char key[CAP_PYTHON_KEY_BYTES]);

/* Where one interpreter's lumilang.get/set/emit/uptime go, and how its faults are told. */
typedef struct {
    bool (*read)(const char *key, cap_python_value_t *out);       /* false: no such key */
    const char *(*write)(const char *key, const char *literal);   /* NULL: queued, else why not */
    const char *(*emit)(const char *verb, const double *value);
    uint32_t (*now_ms)(void);
    void (*begin)(uint32_t budget_ms);                            /* a top level or a handler is about to run */
    /* It raised (`exception`), or ran past `budget_ms` or was stopped (NULL); `what` NULL: it did not compile. */
    void (*failed)(void *exception, const char *what, uint32_t budget_ms);
    void (*say)(const char *text);                                /* a bound met and floored, not a fault */
    const void *module;                                           /* the mp_obj_module_t a script knows as `lumilang` */
    size_t (*read_text)(const char *key, char *out, size_t room);   /* as cap_python_host_t's get_text; NULL: no long text */
    void (*batch)(bool open);   /* a set() call opens (true) and closes (false) around its keys: the host applies them together; NULL: nothing is applied mid-call */
} python_route_t;

/* python_vm.c, called on the interpreter's stack. `compiled` (or NULL) runs between the compile and the top level. */
bool python_vm_start(void *heap, size_t heap_bytes, const char *source, size_t length, const python_route_t *route,   // namecheck: ok python_vm.c's prefix
                     void (*compiled)(void));
void python_vm_stop(void);
void python_vm_abandon(void);     /* a call never came back: nothing runs again, and no teardown touches the interpreter */   // namecheck: ok python_vm.c's prefix
void python_vm_ask(void);        /* the bound looked at inside a long C call; may raise or end the call @req PLG-197 */   // namecheck: ok python_vm.c's prefix
bool python_vm_running(void);     /* up, and no handler failed since */   // namecheck: ok python_vm.c's prefix
bool python_vm_serving(void);     /* running, with a timer or a verb handler */   // namecheck: ok python_vm.c's prefix
bool python_vm_verb(const char *verb);
bool python_vm_tick(uint32_t now_ms);
bool python_vm_due(uint32_t now_ms, uint32_t *wait_ms, bool *frame);   /* as cap_python_due(); reads no VM state */   // namecheck: ok python_vm.c's prefix
bool python_vm_frame_handled(void);       /* running, with an on_frame() handler */   // namecheck: ok python_vm.c's prefix
bool python_vm_frame(uint32_t now_ms);    /* false: no handler, or it failed */   // namecheck: ok python_vm.c's prefix
bool python_vm_has_timers(void);
uint32_t python_vm_handlers_run(void);   /* every handler and top level since boot */
bool python_vm_between_calls(void);   /* no handler runs: every live object is reachable from the roots */

#if CAP_PYTHON_SESSION
uint32_t python_vm_period(unsigned timer);   /* that every()'s, ms */   // namecheck: ok python_vm.c's prefix
bool python_vm_loop(mp_obj_t loop);          /* asyncio's loop as one guarded call, until no task is left; false: the run is over */   // namecheck: ok python_vm.c's prefix

/* python_dev_async.c, for python_vm.c. A registration is an on()'s verb or an every()'s number. @req PLG-191 */
void python_tasks_reset(const char *source, size_t length);   /* a new interpreter for this script: no asyncio, no task */
bool python_task_busy(mp_obj_t registration);       /* the task its handler last started has not ended */
void python_task_forget(mp_obj_t registration);     /* registered anew */
void python_task_take(mp_obj_t returned, mp_obj_t registration);   /* a coroutine becomes a task; TypeError outside a session */
#endif

/* The document's route (python_vm.c), over the cap_python.c functions below. */
extern const python_route_t PYTHON_DOCUMENT_ROUTE;

/* cap_python.c, called by python_vm.c. */
void python_budget_begin(uint32_t milliseconds);
void python_budget_poll(void);   /* the VM hook (port/mpconfigport.h) */
void python_say(const char *format, ...) __attribute__((format(printf, 1, 2)));
void python_say_error(size_t length);   /* the last python_say() ended with an error of that many bytes: cap_python_over() says it alone */
bool python_read(const char *key, cap_python_value_t *out);
const char *python_write(const char *key, const char *literal);   /* NULL: queued, else why not */
size_t python_read_text(const char *key, char *out, size_t room);
/* The text of a string literal as lumilang.set queues it (JSON, escaped) into `out` as get_text says; the length it has. */
size_t python_decode_literal(const char *literal, char *out, size_t room);
const char *python_document_emit(const char *verb, const double *value);
uint32_t python_now_ms(void);

/* ---------------------------------------------------- one queue for both interpreters' writes and emits -- */

#define PYTHON_LITERAL_ROOM (CAP_PYTHON_LITERAL_MAX + 1u)   /* a literal and its NUL, the writer's own bound */
typedef struct { char key[CAP_PYTHON_KEY_BYTES]; } python_write_t;   /* its literal: literals + slot x PYTHON_LITERAL_ROOM */
typedef struct { char verb[CAP_PYTHON_VERB_BYTES]; double value; bool valued; } python_emit_t;

/* What a script set and emitted, until the renderer's task applies it. */
typedef struct {
    python_write_t writes[CAP_PYTHON_WRITES_MAX];
    python_emit_t emits[CAP_PYTHON_EMITS_MAX];
    unsigned write_count, emit_count;
    char *literals;        /* CAP_PYTHON_WRITES_MAX slots of PYTHON_LITERAL_ROOM bytes, the owner's */
    char no_memory[CAP_PYTHON_KEY_BYTES];   /* the renderer had no memory for this key; the next set raises */
} python_queue_t;

extern const char PYTHON_QUEUE_FULL[];   /* the refusal of a full queue, compared by address */
/* NULL: taken; PYTHON_QUEUE_FULL; or why not (the last no-memory key). */
const char *python_queue_write(python_queue_t *queue, const char *key, const char *literal);
const char *python_queue_emit(python_queue_t *queue, const char *verb, const double *value);
const char *python_queue_literal(const python_queue_t *queue, unsigned slot);
/* Every write, a redraw after them, then every emit, through `host` on its task; NULL drops them. Empties it. */
void python_queue_apply(python_queue_t *queue, const cap_python_host_t *host);

/* cap_python.c: a run's last abort point, left on every exit, the jump's included; a held region reboots on a failed check. */
void python_run_enter(nlr_buf_t *outer);
void python_run_leave(void);
void python_run_hold(bool holding);
bool python_run_failed_check(char *text, size_t room);   /* the failed check that ended the run just left, as words */
