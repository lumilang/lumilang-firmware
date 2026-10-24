#pragma once
/* The MicroPython adapter's seam (cap_ble_python.c): the host that runs a script lends it a BLE grant, and ends the
 * scan or connection it left when it stops.
 * cap_python lists ble_python_module as `lumilang.ble` in a set that composes cap_ble (CAP_PYTHON_BLE). @req PLG-109 @req PLG-110 */
#include <stddef.h>
#include <stdint.h>

/* The script's scan stopped and its connection ended, if any; how many (0..2). Call when the script stops. */
size_t cap_ble_python_release(void);

/* The grant ("<target>/<uuid>,..", PYRUN's ble=) the next script connects under; NULL: none, and connect() answers
 * NOT_GRANTED. 0, or ARGUMENT (then none). */
int32_t cap_ble_python_grant(const char *text);

struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t ble_python_module;
