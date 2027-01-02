/* The session's halves, inside cap_python: python_dev_session.c (the worker, the platform and, under PANEL_DEV_PYTHON,
 * the dev protocol and its rings) and python_dev_vm.c / python_dev_http.c (MicroPython-facing). Compiled under
 * CAP_PYTHON_SESSION, an image whose class names it (PLG-134), for a network-granted app (PLG-124), and under
 * PANEL_DEV_PYTHON, which implies it. @req DEV-49 @req PLG-124 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "cap_python.h"
#include "cap_python_dev.h"

/* The contract's bounds; a host test compiles them smaller so a stall or a budget runs in a second. */
#ifndef PYTHON_DEV_STALL_NOTE_MS
#define PYTHON_DEV_STALL_NOTE_MS 2000u    /* print() blocked this long: one `stalled` event */
#endif
#ifndef PYTHON_DEV_STALL_END_MS
#define PYTHON_DEV_STALL_END_MS 60000u    /* no PYACK this long while print() waits: done "stalled" */
#endif
#ifndef PYTHON_DEV_CALL_MS
#define PYTHON_DEV_CALL_MS 15000u         /* one blocking call's wait (http, stdin.read, get): lumilang.http's own default */
#endif
#ifndef PYTHON_DEV_CPU_MS
#define PYTHON_DEV_CPU_MS 60000u          /* a PYRUN's interpreter time, waits excluded */
#endif
#define WATCH_ROUNDS 10u   /* looks at a worker that gave no sign of life before it is stopped for good */
#ifdef PYTHON_DEV_TEST_BOUNDS
/* Wall time less waits: on a loaded host runner a case whose point is not the budget widens it (megabytes). */
extern uint32_t python_dev_cpu_limit;
#define PYTHON_DEV_CPU_BOUND python_dev_cpu_limit
extern uint32_t python_dev_minute_ms;   /* one of an arming's minutes, for a case that lets it run out */
#define PYTHON_DEV_MINUTE python_dev_minute_ms
extern uint32_t python_dev_watch_ms;
#define WATCH_MS python_dev_watch_ms
extern size_t python_app_heap_limit;   /* a case runs an app in a smaller heap */
#define PYTHON_APP_HEAP_BOUND python_app_heap_limit
#else
#define PYTHON_DEV_CPU_BOUND PYTHON_DEV_CPU_MS
#define PYTHON_DEV_MINUTE 60000u
#define WATCH_MS 1000u
#define PYTHON_APP_HEAP_BOUND PYTHON_APP_HEAP_BYTES
#endif
#ifdef ESP_PLATFORM
#define PYTHON_DEV_WORKER_STACK (32u * 1024u)   /* PSRAM */
#define PYTHON_DEV_STACK_MARGIN (4u * 1024u)    /* below the stack check, for the C frames a raise still runs */
#else
#define PYTHON_DEV_WORKER_STACK (1024u * 1024u)
#define PYTHON_DEV_STACK_MARGIN (64u * 1024u)   /* a sanitizer's larger frames */
#endif
#define PYTHON_DEV_HEAP_BYTES (1024u * 1024u)   /* the session's own heap, PSRAM, taken at PYGO and freed at its end */
#ifndef PYTHON_APP_HEAP_BYTES
#define PYTHON_APP_HEAP_BYTES (128u * 1024u)    /* a granted app's heap, PSRAM: Sonos's peak (32-48 KB on the host) x2 */
#endif
#define PYTHON_DEV_HTTP_RING 4096u              /* a response body between cap_https's task and Response.read() */
#define PYTHON_DEV_UPLOAD_RING 2048u            /* a streamed request body between the script and cap_https */
#define PYTHON_DEV_READ_MAX 1024u               /* Response.read(n) and stdin.read(n) hand at most this */
#define PYTHON_DEV_VERBS_MAX 8u                 /* on(verb) taps waiting for the worker */
#define PYTHON_DEV_I2C_OWNER "dev-python"
#define PYTHON_APP_HEAP_SAY_MS 30000u           /* an app's heap and stack line in the log */
#ifndef PYTHON_APP_CALL_CPU_MS
#define PYTHON_APP_CALL_CPU_MS 10000u           /* an app's top level, one handler or one step of a task, waits excluded; lumilang.ssdp's 5 s counts */
#endif
#define PYTHON_APP_STEP_GRACE_MS 1000u          /* for a task told that its step ran past it, before the app ends @req PLG-191 */

typedef enum { DEV_OK, DEV_STOP, DEV_BUDGET, DEV_STALLED, DEV_ERROR } dev_wait_t;   /* DEV_ERROR: the script raised */

/* ---------------------------------------------------------------- session.c, for the VM half -- */

/* print(), lumilang.write() and a traceback: blocks while the output ring is full (not counted as interpreter time). */
dev_wait_t python_dev_write(const char *data, size_t length);
/* stdin bytes into `out`; *got 0 at EOF. Waits at most PYTHON_DEV_CALL_MS for the first byte. */
dev_wait_t python_dev_stdin_read(uint8_t *out, size_t room, size_t *got);
/* A wait of the VM half's own (http, get): `ready` polled every few ms until true, stop, or PYTHON_DEV_CALL_MS. */
dev_wait_t python_dev_wait(bool (*ready)(void *context), void *context, uint32_t bound_ms);
/* The session ends for `why`, named; the interpreter is aborted at its next hook. */
void python_dev_end(dev_wait_t why, const char *detail);
/* The VM hook: CPU budget, PYSTOP, expiry; yields a tick now and then so the idle task runs. */
void python_dev_poll(void);
void python_dev_started(void);
void python_dev_call_begin(bool step);   /* a top level or handler begins, or a task's next step: an app's per-call bound restarts */
void python_dev_error(const char *phase, const char *detail);
uint32_t python_dev_now_ms(void);
void python_dev_sleep_ms(uint32_t milliseconds);
void python_dev_nap(uint32_t milliseconds);   /* the worker's, in a wait: a sleep that counts as a sign of life */
const char *python_dev_stuck(void);           /* why no script runs until a restart, or NULL */
void python_dev_lock(void);
void python_dev_unlock(void);
/* lumilang.set/emit for the UI task; NULL queued, else why not (the queue is full past the call bound). */
const char *python_dev_queue_write(const char *key, const char *literal);
void python_dev_batch(bool open);   /* one lumilang.set call is writing: the UI task applies its keys after the call, together */
const char *python_dev_queue_emit(const char *verb, const double *value);
/* lumilang.get through the UI task: false for no such key. */
/* cap_secret_use() on the UI task (NVS is read with the flash cache off, and the worker's stack is in PSRAM) for the app that
 * runs, into `out`; ESP_ERR_NOT_SUPPORTED when the run acts for no app or the build keeps no secrets. @req SEC-67 */
dev_wait_t python_dev_secret(const char *name, const char *origin, char *out, size_t room, esp_err_t *result);
void python_app_secrets(const char *app);
/* `call` on the UI task, for what may not run on a stack in PSRAM (NVS); *done whether it ran before the wait ended. */
dev_wait_t python_dev_on_ui(void (*call)(void *context), void *context, bool *done);
/* What the app that runs stored as `name`, there as well: read into `bytes`, which have `length`, or written, NULL forgetting it, as
 * cap_keep_app_get() and cap_keep_app_set() say it; ESP_ERR_NOT_SUPPORTED when the run acts for no app. @req PLG-206 */
typedef struct { const char *name; void *bytes; size_t length; bool write; esp_err_t result; } python_store_t;
dev_wait_t python_dev_store(python_store_t *asked);
dev_wait_t python_dev_get(const char *key, cap_python_value_t *out, bool *found);
/* lumilang.render() and lumilang.document() through the UI task (cap_python_dev_renderer_t). */
dev_wait_t python_dev_render(const char *document, const char *state, bool *loaded, char *why, size_t room);
dev_wait_t python_dev_document(char *out, size_t room, long *length);
/* A tap's verb for the session's on() handlers; false when none waits. */
bool python_dev_take_verb(char *out, size_t room);
/* A task for cap_https; false when none could be made. */
bool python_dev_spawn(void (*body)(void *context), void *context);
bool python_dev_transferring(void);   /* that task is taken: a spawn would be refused */
/* A task ended by an exception nobody awaited: `text` names it; `alone`, only the task ended. @req PLG-191 */
void python_dev_task_failed(const char *text, bool alone);
void *python_dev_alloc(size_t bytes);   /* PSRAM where the board has it */
void python_dev_free(void *memory);

/* ---------------------------------------------------------------- vm.c, for the session half -- */

/* Compile and run `source` in `heap` on the worker's stack, then serve its every()/on() handlers until they are gone
 * or the session ends. Reports through python_dev_started/error/end. */
void python_dev_vm_run(void *heap, size_t heap_bytes, const char *source, size_t length);
void python_dev_http_cancel_all(void);
void python_dev_last_line(void *exception, char *out, size_t room);   /* its error, without the traceback */
void python_dev_handlers_run(void);     /* the timers that are due and the taps that wait */
void python_dev_step_overran(void);     /* raises in the running task at its next branch */
void python_dev_http_stuck_locked(void);   /* the worker never reads on: its transfers end, their jobs stay */
/* Closes every lumilang.xml stream and every JSON filter the script left open (python_dev_stream.c, python_dev_filter.c). */
void python_dev_stream_release_all(void);
void python_dev_filter_release_all(void);
void python_dev_vm_abort(void);          /* the interpreter stops at its next pending check */
/* A blocking call's outcome: back to the script on DEV_OK, else the session ends here (a budget names `what`). */
void python_dev_waited(dev_wait_t outcome, const char *what);
size_t python_dev_vm_heap_free(void);   /* the session ended: every request still streaming is told to stop */

/* ---------------------------------------------------------------- an app, for cap_python.c -- @req PLG-124 */

/* `source` copied and run on the worker once the run before it ends; NULL, or why not: no PSRAM or a dev session. */
const char *python_app_start(const char *source, size_t length);
void python_app_stop(void);              /* the app ends at its next hook or wait; nothing it queued is applied */
bool python_app_running(void);           /* started or waiting to and not told to stop, or its last writes not yet applied */
const char *python_app_over(void);       /* why the last app ended by no choice of its own; NULL for none @req PLG-190 */
bool python_app_holds(void);             /* the worker's app run, stopped or not, has not given the interpreter back */
bool python_app_rendering(void);         /* the UI task is loading an app's own lumilang.render(): PANEL_PYTHON_SESSION */
void python_session_tick(void);          /* the UI task: what the worker's script set, emitted, rendered or asked */
#ifndef ESP_PLATFORM
/* A host test's census: python_dev_alloc's bytes not yet freed (returned), the session's live tasks, and what it
 * holds, named, into `named`. */
size_t python_dev_held(unsigned *tasks, char *named, size_t room);
#endif

/* ---------------------------------------------------------------- the seams cap_python.c keeps -- */

bool python_dev_owns_vm(void);           /* the dev worker holds the interpreter */
bool python_dev_doc_enter(void);         /* a document call may run (no session claims the interpreter) */
void python_dev_doc_leave(void);
bool python_dev_forward_verb(const char *verb);   /* a tap while a session runs: queued for its on() */
void python_dev_print(const char *text, size_t length);   /* MP_PLAT_PRINT_STRN (port/mpconfigport.h) */
const cap_python_host_t *python_dev_doc_host(void);       /* cap_python.c's renderer, for get/set/emit */
void python_doc_interpreter_release(void);        /* cap_python.c: the document's script stopped for the session */

/* ---------------------------------------------------------------- python_dev_codec.c -- */

size_t python_dev_base64_encode(const uint8_t *in, size_t length, char *out, size_t room);   /* chars, NUL added */
long python_dev_base64_decode(const char *in, uint8_t *out, size_t room);                   /* bytes, -1 refused */
void python_dev_sha256(const void *data, size_t length, uint8_t digest[32]);
