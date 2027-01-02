/* The `lumilang` functions the document's interpreter (python_vm.c) and the session's (python_dev_vm.c) share, each
 * routed by the python_route_t it started with. MicroPython-facing. */
#pragma once

#include "py/obj.h"

#include "cap_python.h"

extern const mp_obj_fun_builtin_fixed_t python_lumilang_get_obj, python_lumilang_on_obj, python_lumilang_every_obj, python_lumilang_uptime_obj;   // namecheck: ok MicroPython's MP_DEFINE_CONST_FUN_OBJ names its objects _obj
extern const mp_obj_fun_builtin_var_t python_lumilang_set_obj, python_lumilang_emit_obj;   // namecheck: ok MicroPython's MP_DEFINE_CONST_FUN_OBJ names its objects _obj
extern const mp_rom_obj_tuple_t python_lumilang_version_obj;   /* (major, minor) @req PLG-209 */   // namecheck: ok MicroPython names its objects _obj
/* python_json.c: a number, a boolean, a string or a flat list or tuple of them as JSON text; raises past CAP_PYTHON_LITERAL_MAX or on any other type. */
void python_literal_text(mp_obj_t value, vstr_t *out);
/* lumilang.storage's text of a value into `out`, which grows as the value needs, so a small value takes a small piece of the heap. ValueError past
 * `room`, and for a whole number over 18 digits, which would be read back as a float. */
void python_json_kept(void *value, vstr_t *out, size_t room);
/* python_vm.c: the bytes of the UTF-8 sequence at `at`, its code point in `point`; 0 for one cut short, overlong, a surrogate or past U+10FFFF. */
size_t python_utf8_sequence(const byte *at, size_t left, uint32_t *point);
/* python_vm.c: a device's bytes as a str, each byte that is not in whole UTF-8 as U+FFFD, never a UnicodeError;
 * with `cut`, a sequence the end cuts short is dropped instead. */
mp_obj_t python_device_text(const char *data, size_t length, bool cut);
/* LumiLang's number functions, which lumilang.c defines (plugin/host/python_number_host.c on a host with no renderer): `second` is read by the two-argument ones.
 * Not in cap_python.h, which publishes what the capability provides. */
float lumilang_python_number(cap_python_number_t function, float first, float second);
/* The first entries of either module's table. */
#define PYTHON_LUMILANG_CORE_ENTRIES \
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_lumilang) }, \
    { MP_ROM_QSTR(MP_QSTR_version), MP_ROM_PTR(&python_lumilang_version_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR(&python_lumilang_get_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_set), MP_ROM_PTR(&python_lumilang_set_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_on), MP_ROM_PTR(&python_lumilang_on_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_every), MP_ROM_PTR(&python_lumilang_every_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_emit), MP_ROM_PTR(&python_lumilang_emit_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_uptime), MP_ROM_PTR(&python_lumilang_uptime_obj) },
