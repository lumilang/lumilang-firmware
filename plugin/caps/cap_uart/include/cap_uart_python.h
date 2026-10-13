#pragma once
/* The MicroPython adapter's two seams (cap_uart_python.c): the host that runs a script lends it a grant before the
 * script starts and releases its port when it stops. cap_python lists uart_python_module as `lumilang.uart`.
 * @req PLG-105 */
#include <stddef.h>

#include "cap_uart.h"

/* The grant the next script runs under, copied; NULL: none, and lumilang.uart.open() answers DENIED. */
void cap_uart_python_grant(const cap_uart_grant_t *grant);

/* Every port the script opened, closed; how many. Call when the script stops. */
size_t cap_uart_python_release(void);

struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t uart_python_module;
