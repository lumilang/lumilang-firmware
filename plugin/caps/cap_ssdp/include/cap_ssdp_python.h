#pragma once
/* cap_python lists ssdp_python_module (cap_ssdp_python.c) as `lumilang.ssdp`. @req PLG-116 */
struct _mp_obj_module_t;   // namecheck: ok MicroPython's type
extern const struct _mp_obj_module_t ssdp_python_module;
