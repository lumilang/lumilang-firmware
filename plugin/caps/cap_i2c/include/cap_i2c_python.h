#pragma once
/* The MicroPython adapter's two seams (cap_i2c_python.c): the host that runs a script lends it a grant before the
 * script starts and releases its handles when it stops. cap_python lists i2c_python_module as `lumilang.i2c`.
 * @req PLG-104 */
#include <stddef.h>

#include "cap_i2c.h"

/* The grant the next script runs under, copied; NULL: none, and lumilang.i2c.open() answers DENIED. */
void cap_i2c_python_grant(const cap_i2c_grant_t *grant);

/* Every handle the script opened, closed; how many. Call when the script stops. */
size_t cap_i2c_python_release(void);

struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t i2c_python_module;
