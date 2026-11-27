/* The dev session's halves, inside cap_python: python_dev_session.c (the protocol, the rings, the worker, the
 * platform) and python_dev_vm.c / python_dev_http.c (MicroPython-facing; genembed.py scans them only under
 * PANEL_DEV_PYTHON=1). Nothing here exists in an image without it. @req DEV-49 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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
#ifdef PYTHON_DEV_TEST_BOUNDS
/* Wall time less waits: on a loaded host runner a case whose point is not the budget widens it (megabytes). */
extern uint32_t python_dev_cpu_limit;
#define PYTHON_DEV_CPU_BOUND python_dev_cpu_limit
#else
#define PYTHON_DEV_CPU_BOUND PYTHON_DEV_CPU_MS
#endif
#ifdef ESP_PLATFORM
#define PYTHON_DEV_WORKER_STACK (32u * 1024u)   /* PSRAM */
#define PYTHON_DEV_STACK_MARGIN (4u * 1024u)    /* below the stack check, for the C frames a raise still runs */
#else
#define PYTHON_DEV_WORKER_STACK (1024u * 1024u)
#define PYTHON_DEV_STACK_MARGIN (64u * 1024u)   /* a sanitizer's larger frames */
#endif
#define PYTHON_DEV_HEAP_BYTES (1024u * 1024u)   /* the session's own heap, PSRAM, taken at PYGO and freed at its end */
#define PYTHON_DEV_HTTP_RING 4096u              /* a response body between cap_https's task and Response.read() */
#define PYTHON_DEV_UPLOAD_RING 2048u            /* a streamed request body between the script and cap_https */
#define PYTHON_DEV_READ_MAX 1024u               /* Response.read(n) and stdin.read(n) hand at most this */
#define PYTHON_DEV_WRITES_MAX 16u               /* lumilang.set keys waiting for the UI task */
#define PYTHON_DEV_EMITS_MAX 8u
#define PYTHON_DEV_VERBS_MAX 8u                 /* on(verb) taps waiting for the worker */
#define PYTHON_DEV_I2C_OWNER "dev-python"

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
void python_dev_error(const char *phase, const char *detail);
uint32_t python_dev_now_ms(void);
void python_dev_sleep_ms(uint32_t milliseconds);
void python_dev_lock(void);
void python_dev_unlock(void);
/* lumilang.set/emit for the UI task; NULL queued, else why not (the queue is full past the call bound). */
const char *python_dev_queue_write(const char *key, const char *literal);
const char *python_dev_queue_emit(const char *verb, const double *value);
/* lumilang.get through the UI task: false for no such key. */
dev_wait_t python_dev_get(const char *key, cap_python_value_t *out, bool *found);
/* lumilang.render() and lumilang.document() through the UI task (cap_python_dev_renderer_t). */
dev_wait_t python_dev_render(const char *document, const char *state, bool *loaded, char *why, size_t room);
dev_wait_t python_dev_document(char *out, size_t room, long *length);
/* A tap's verb for the session's on() handlers; false when none waits. */
bool python_dev_take_verb(char *out, size_t room);
/* A task for cap_https; false when none could be made. */
bool python_dev_spawn(void (*body)(void *context), void *context);
void *python_dev_alloc(size_t bytes);   /* PSRAM where the board has it */
void python_dev_free(void *memory);

/* ---------------------------------------------------------------- vm.c, for the session half -- */

/* Compile and run `source` in `heap` on the worker's stack, then serve its every()/on() handlers until they are gone
 * or the session ends. Reports through python_dev_started/error/end. */
void python_dev_vm_run(void *heap, size_t heap_bytes, const char *source, size_t length);
void python_dev_http_cancel_all(void);
/* Closes every lumilang.json/lumilang.xml stream the script left open (python_dev_stream.c). */
void python_dev_stream_release_all(void);
void python_dev_vm_abort(void);          /* the interpreter stops at its next pending check */
/* A blocking call's outcome: back to the script on DEV_OK, else the session ends here (a budget names `what`). */
void python_dev_waited(dev_wait_t outcome, const char *what);
size_t python_dev_vm_heap_free(void);   /* the session ended: every request still streaming is told to stop */

/* ---------------------------------------------------------------- the seams cap_python.c keeps -- */

bool python_dev_owns_vm(void);           /* the dev worker holds the interpreter */
bool python_dev_doc_enter(void);         /* a document call may run (no session claims the interpreter) */
void python_dev_doc_leave(void);
bool python_dev_forward_verb(const char *verb);   /* a tap while a session runs: queued for its on() */
void python_dev_print(const char *text, size_t length);   /* MP_PLAT_PRINT_STRN (port/mpconfigport.h) */
const cap_python_host_t *python_dev_doc_host(void);       /* cap_python.c's renderer, for get/set/emit */
void python_doc_interpreter_release(void);        /* cap_python.c: the document's script stopped for the session */

/* ---------------------------------------------------------------- python_dev_json.c -- */

/* `value` (dict, list, str, int, float, bool, None) as compact JSON into `out`; its length. Raises ValueError for
 * another type, a depth past 32, a non-finite number or `room` exceeded. */
size_t python_dev_json_write(void *value, char *out, size_t room);
/* JSON text as dicts, lists, str, int, float, bool and None; raises ValueError naming the offset that broke. */
void *python_dev_json_read(const char *text, size_t length);

/* ---------------------------------------------------------------- python_dev_codec.c -- */

size_t python_dev_base64_encode(const uint8_t *in, size_t length, char *out, size_t room);   /* chars, NUL added */
long python_dev_base64_decode(const char *in, uint8_t *out, size_t room);                   /* bytes, -1 refused */
typedef struct { uint32_t state[8]; uint64_t bytes; uint8_t block[64]; size_t used; } python_dev_sha256_t;
void python_dev_sha256_begin(python_dev_sha256_t *hash);
void python_dev_sha256_add(python_dev_sha256_t *hash, const void *data, size_t length);
void python_dev_sha256_end(python_dev_sha256_t *hash, uint8_t digest[32]);
