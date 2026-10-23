/* What lumilang.set(), lumilang.get() and lumilang.emit() make of their arguments, shared by the document's interpreter
 * (python_vm.c) and the dev session's (python_dev_vm.c), each with its own queue behind it. MicroPython-facing. */
#pragma once

#include <stdbool.h>

#include "py/obj.h"

typedef const char *(*python_writer_t)(const char *key, const char *literal);   /* NULL: queued, else why not */

void python_key_text(mp_obj_t key, char *out);         /* CAP_PYTHON_KEY_BYTES; raises past it */
void python_literal_text(mp_obj_t value, char *out);   /* CAP_PYTHON_LITERAL_BYTES: a number, a boolean or a plain string */
/* set("key", value) or set(key=value, ...), each pair through `writer`; raises what it refuses. */
mp_obj_t python_set_arguments(size_t count, const mp_obj_t *arguments, mp_map_t *keywords, python_writer_t writer);
/* emit(verb, value=None): the verb into `verb` (CAP_PYTHON_VERB_BYTES); true and *value when it has a value. */
bool python_emit_arguments(size_t count, const mp_obj_t *arguments, char *verb, double *value);
