#pragma once
/* Test-only: every IDF sleep and pad call the code under test makes lands here in order, as text. @req PWR-9 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern char wake_trace_text[4096];
extern uint32_t wake_trace_causes;
extern uint64_t wake_trace_pad_status;

static inline void wake_trace(const char *format, ...)
{
    size_t used = strlen(wake_trace_text);
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(wake_trace_text + used, sizeof wake_trace_text - used, format, arguments);
    va_end(arguments);
    strncat(wake_trace_text, "\n", sizeof wake_trace_text - strlen(wake_trace_text) - 1);
}
