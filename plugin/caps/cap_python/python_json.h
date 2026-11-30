#pragma once
/* JSON both ways for scripts (python_json.c); python_literal_text (python_lumilang_core.h) is its lumilang.set writer. @req PLG-119 */
#include <stddef.h>

/* Raises as json.dumps does, and ValueError past `room`; the length written. */
size_t python_json_write(void *value, char *out, size_t room);
/* Raises as json.loads does: ValueError naming the byte that broke, or the depth. */
void *python_json_read(const char *text, size_t length);
/* A literal json_stream checked, as its value: an int while it fits the target's small int, else a float. */
void *python_json_scalar(const char *text, size_t length);
