/* The interpreter half of cap_python: MicroPython-facing and platform-free, so the qstr scan reads it
 * (genembed.py) and a host test runs it. cap_python.c is the other half. @req PLG-102 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cap_python.h"
#include "py/nlr.h"

/* Measured at -O2: mp_compile() takes under 900 B and 208 B a node (xtensa `try`); remeasure on a MicroPython bump. */
#define PYTHON_COMPILE_BASE_BYTES  1024u
#define PYTHON_COMPILE_NODE_BYTES   224u

/* python_vm.c, called by cap_python.c on the interpreter's stack. */
bool python_vm_start(void *heap, size_t heap_bytes, const char *source, size_t length);
void python_vm_stop(void);
bool python_vm_running(void);
bool python_vm_verb(const char *verb);
bool python_vm_tick(uint32_t now_ms);
bool python_vm_has_timers(void);
uint32_t python_vm_handlers_run(void);   /* every handler and top level since boot */
bool python_vm_between_calls(void);   /* no handler runs: every live object is reachable from the roots */

/* cap_python.c, called by python_vm.c. */
void python_budget_begin(uint32_t milliseconds);
void python_budget_poll(void);   /* the VM hook (port/mpconfigport.h) */
void python_say(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool python_read(const char *key, cap_python_value_t *out);
const char *python_write(const char *key, const char *literal);   /* NULL: queued, else why not */
const char *python_queue_emit(const char *verb, const double *value);
uint32_t python_now_ms(void);

/* cap_python.c: a run's last abort point, left on every exit, the jump's included; a held region reboots on a failed check. */
void python_run_enter(nlr_buf_t *outer);
void python_run_leave(void);
void python_run_hold(bool holding);
bool python_run_failed_check(char *text, size_t room);   /* the failed check that ended the run just left, as words */
