#pragma once
/* cap_python lists network_python_module (cap_network_python.c) as `lumilang.network`. @req NET-6 */
struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t network_python_module;
