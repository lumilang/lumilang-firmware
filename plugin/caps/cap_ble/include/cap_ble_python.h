#pragma once
/* The MicroPython adapter's seam (cap_ble_python.c): the host that runs a script ends the scan it started when it stops.
 * cap_python lists ble_python_module as `lumilang.ble` in a set that composes cap_ble (CAP_PYTHON_BLE). @req PLG-109 */
#include <stddef.h>

/* The script's scan stopped, if one runs; how many (0 or 1). Call when the script stops. */
size_t cap_ble_python_release(void);

struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t ble_python_module;
