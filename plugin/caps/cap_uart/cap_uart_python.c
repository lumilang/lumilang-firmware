/* `lumilang.uart` for a MicroPython script: an adapter onto cap_uart.h and nothing else. No image compiles it yet:
 * cap_python lists no uart_python_module. A script runs on the renderer's task, so nothing here waits: write passes
 * the FIFO what fits, read takes what the ring holds. Every call answers a count or a negative CAP_UART_ERR_*.
 * @req PLG-105 */
#include <string.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "cap_uart.h"
#include "cap_uart_python.h"

static cap_uart_grant_t s_grant;
static bool s_granted;

void cap_uart_python_grant(const cap_uart_grant_t *grant)
{
    s_granted = grant != NULL;
    if (grant) s_grant = *grant;
}

size_t cap_uart_python_release(void)
{
    return s_granted ? cap_uart_close_owner(s_grant.owner) : 0;
}

static mp_obj_t answer(int32_t code) { return MP_OBJ_NEW_SMALL_INT(code); }

/* The script's own open handle, or 0, which every call refuses as HANDLE. */
static int32_t handle_of(mp_obj_t handle)
{
    int32_t value = (int32_t) mp_obj_get_int(handle);
    return s_granted && cap_uart_owned(value, s_grant.owner) ? value : 0;
}

/* lumilang.uart.open(baud, bits=8, parity="N", stop=1): a handle on the granted port. */
static mp_obj_t uart_open(size_t count, const mp_obj_t *arguments)
{
    if (!s_granted) return answer(CAP_UART_ERR_DENIED);
    cap_uart_format_t format = {(uint32_t) mp_obj_get_int(arguments[0]), 8, 'N', 1};
    if (count > 1) format.data_bits = (uint8_t) mp_obj_get_int(arguments[1]);
    if (count > 2) {
        size_t length = 0;
        const char *parity = mp_obj_str_get_data(arguments[2], &length);
        format.parity = length == 1 ? parity[0] : '?';   /* anything else is refused as ARGUMENT */
    }
    if (count > 3) format.stop_bits = (uint8_t) mp_obj_get_int(arguments[3]);
    return answer(cap_uart_open(&s_grant, &format));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(uart_open_obj, 1, 4, uart_open);   // namecheck: ok MicroPython's macro

/* lumilang.uart.write(handle, data): how many bytes the FIFO took. */
static mp_obj_t uart_write(mp_obj_t handle, mp_obj_t data)
{
    int32_t own_handle = handle_of(handle);
    mp_buffer_info_t out;   /* taken after the handle's __int__: no pointer into a script object is held while it runs */
    mp_get_buffer_raise(data, &out, MP_BUFFER_READ);
    return answer(cap_uart_write(own_handle, out.buf, out.len, 0));
}
static MP_DEFINE_CONST_FUN_OBJ_2(uart_write_obj, uart_write);   // namecheck: ok MicroPython's macro

/* lumilang.uart.read(handle): what arrived as bytes, b"" for none, or a code. */
static mp_obj_t uart_read(mp_obj_t handle)
{
    uint8_t bytes[CAP_UART_READ_MAX];
    int32_t got = cap_uart_read(handle_of(handle), bytes, sizeof bytes, 0);
    return got < 0 ? answer(got) : mp_obj_new_bytes(bytes, (size_t) got);
}
static MP_DEFINE_CONST_FUN_OBJ_1(uart_read_obj, uart_read);   // namecheck: ok MicroPython's macro

static mp_obj_t uart_available(mp_obj_t handle) { return answer(cap_uart_available(handle_of(handle))); }
static MP_DEFINE_CONST_FUN_OBJ_1(uart_available_obj, uart_available);   // namecheck: ok MicroPython's macro

static mp_obj_t uart_dropped(mp_obj_t handle) { return answer(cap_uart_dropped(handle_of(handle))); }
static MP_DEFINE_CONST_FUN_OBJ_1(uart_dropped_obj, uart_dropped);   // namecheck: ok MicroPython's macro

static mp_obj_t uart_close(mp_obj_t handle) { return answer(cap_uart_close(handle_of(handle))); }
static MP_DEFINE_CONST_FUN_OBJ_1(uart_close_obj, uart_close);   // namecheck: ok MicroPython's macro

static mp_obj_t uart_error_name(mp_obj_t code)
{
    const char *name = cap_uart_error_name((int32_t) mp_obj_get_int(code));
    return mp_obj_new_str(name, strlen(name));
}
static MP_DEFINE_CONST_FUN_OBJ_1(uart_error_name_obj, uart_error_name);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t uart_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_uart) },
    { MP_ROM_QSTR(MP_QSTR_open), MP_ROM_PTR(&uart_open_obj) },
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&uart_write_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&uart_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_available), MP_ROM_PTR(&uart_available_obj) },
    { MP_ROM_QSTR(MP_QSTR_dropped), MP_ROM_PTR(&uart_dropped_obj) },
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&uart_close_obj) },
    { MP_ROM_QSTR(MP_QSTR_error_name), MP_ROM_PTR(&uart_error_name_obj) },
};
static MP_DEFINE_CONST_DICT(uart_globals, uart_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t uart_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &uart_globals,
};
