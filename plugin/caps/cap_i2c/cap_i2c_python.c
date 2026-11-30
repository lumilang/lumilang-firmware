/* `lumilang.i2c` for a MicroPython script: an adapter onto cap_i2c.h and nothing else. cap_python compiles it (this
 * capability.json's `python_source`) and lists i2c_python_module in the `lumilang` module. A script reaches only the
 * grant its host lent (cap_i2c_python_grant); every call answers a count or a negative CAP_I2C_ERR_*, so a bus
 * fault never stops a script. A read answers `bytes` (the port's ROM level has no bytearray). @req PLG-104 */
#include <string.h>

#include "py/obj.h"
#include "py/objlist.h"
#include "py/runtime.h"

#include "cap_i2c.h"
#include "cap_i2c_python.h"

/* Inside a handler's 20 ms budget: 64 bytes at 100 kHz take about 6 ms. */
#define SCRIPT_TIMEOUT_MS 10u

static cap_i2c_grant_t s_grant;
static bool s_granted;

void cap_i2c_python_grant(const cap_i2c_grant_t *grant)
{
    s_granted = grant != NULL;
    if (grant) s_grant = *grant;
}

size_t cap_i2c_python_release(void)
{
    return s_granted ? cap_i2c_close_owner(s_grant.owner) : 0;
}

static mp_obj_t answer(int32_t code) { return MP_OBJ_NEW_SMALL_INT(code); }

/* The script's own open handle, or 0, which every call refuses as HANDLE. */
static int32_t handle_of(mp_obj_t handle)
{
    int32_t value = (int32_t) mp_obj_get_int(handle);
    return s_granted && cap_i2c_owned(value, s_grant.owner) ? value : 0;
}

static uint8_t address_of(mp_obj_t address)
{
    mp_int_t value = mp_obj_get_int(address);
    return value < 0 || value > 0x7F ? 0 : (uint8_t) value;   /* 0 is refused as ARGUMENT by cap_i2c */
}

/* lumilang.i2c.open(): a handle on the granted bus, or DENIED when the app was granted none. */
static mp_obj_t i2c_open(void)
{
    return answer(s_granted ? cap_i2c_open(&s_grant) : CAP_I2C_ERR_DENIED);
}
static MP_DEFINE_CONST_FUN_OBJ_0(i2c_open_obj, i2c_open);   // namecheck: ok MicroPython's macro

/* lumilang.i2c.scan(handle): a list of the granted addresses that answer, or a code. */
static mp_obj_t i2c_scan(mp_obj_t handle)
{
    uint8_t found[CAP_I2C_ADDRESSES_MAX];
    int32_t count = cap_i2c_scan(handle_of(handle), found, sizeof found);
    if (count < 0) return answer(count);
    mp_obj_t list = mp_obj_new_list(0, NULL);
    for (int32_t index = 0; index < count; index++) mp_obj_list_append(list, MP_OBJ_NEW_SMALL_INT(found[index]));
    return list;
}
static MP_DEFINE_CONST_FUN_OBJ_1(i2c_scan_obj, i2c_scan);   // namecheck: ok MicroPython's macro

/* lumilang.i2c.write(handle, address, data) */
static mp_obj_t i2c_write(mp_obj_t handle, mp_obj_t address, mp_obj_t data)
{
    int32_t own_handle = handle_of(handle);
    uint8_t device_address = address_of(address);
    mp_buffer_info_t out;   /* taken after every __int__: no pointer into a script object is held while one runs */
    mp_get_buffer_raise(data, &out, MP_BUFFER_READ);
    return answer(cap_i2c_write(own_handle, device_address, out.buf, out.len, SCRIPT_TIMEOUT_MS));
}
static MP_DEFINE_CONST_FUN_OBJ_3(i2c_write_obj, i2c_write);   // namecheck: ok MicroPython's macro

/* The reply as bytes, or the code. */
static mp_obj_t reply(int32_t moved, const uint8_t *bytes)
{
    return moved < 0 ? answer(moved) : mp_obj_new_bytes(bytes, (size_t) moved);
}

static size_t length_of(mp_obj_t length)
{
    mp_int_t value = mp_obj_get_int(length);
    return value < 0 ? 0 : value > (mp_int_t) CAP_I2C_TRANSFER_MAX ? CAP_I2C_TRANSFER_MAX + 1 : (size_t) value;
}

/* lumilang.i2c.read(handle, address, length): bytes, or a code. */
static mp_obj_t i2c_read(mp_obj_t handle, mp_obj_t address, mp_obj_t length)
{
    uint8_t bytes[CAP_I2C_TRANSFER_MAX + 1];
    return reply(cap_i2c_read(handle_of(handle), address_of(address), bytes, length_of(length),
                              SCRIPT_TIMEOUT_MS), bytes);
}
static MP_DEFINE_CONST_FUN_OBJ_3(i2c_read_obj, i2c_read);   // namecheck: ok MicroPython's macro

/* lumilang.i2c.write_read(handle, address, data, length): one transaction, a repeated start between; bytes or a code. */
static mp_obj_t i2c_write_read(size_t count, const mp_obj_t *arguments)
{
    (void) count;
    int32_t own_handle = handle_of(arguments[0]);
    uint8_t device_address = address_of(arguments[1]);
    size_t wanted = length_of(arguments[3]);
    mp_buffer_info_t out;   /* after every __int__, as in i2c_write() */
    mp_get_buffer_raise(arguments[2], &out, MP_BUFFER_READ);
    uint8_t bytes[CAP_I2C_TRANSFER_MAX + 1];
    return reply(cap_i2c_write_read(own_handle, device_address, out.buf, out.len, bytes, wanted, SCRIPT_TIMEOUT_MS), bytes);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(i2c_write_read_obj, 4, 4, i2c_write_read);   // namecheck: ok MicroPython's macro

static mp_obj_t i2c_close(mp_obj_t handle) { return answer(cap_i2c_close(handle_of(handle))); }
static MP_DEFINE_CONST_FUN_OBJ_1(i2c_close_obj, i2c_close);   // namecheck: ok MicroPython's macro

static mp_obj_t i2c_error_name(mp_obj_t code)
{
    const char *name = cap_i2c_error_name((int32_t) mp_obj_get_int(code));
    return mp_obj_new_str(name, strlen(name));
}
static MP_DEFINE_CONST_FUN_OBJ_1(i2c_error_name_obj, i2c_error_name);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t i2c_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_i2c) },
    { MP_ROM_QSTR(MP_QSTR_open), MP_ROM_PTR(&i2c_open_obj) },
    { MP_ROM_QSTR(MP_QSTR_scan), MP_ROM_PTR(&i2c_scan_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&i2c_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&i2c_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_read), MP_ROM_PTR(&i2c_write_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&i2c_close_obj) },
    { MP_ROM_QSTR(MP_QSTR_error_name), MP_ROM_PTR(&i2c_error_name_obj) },
};
static MP_DEFINE_CONST_DICT(i2c_globals, i2c_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t i2c_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &i2c_globals,
};
