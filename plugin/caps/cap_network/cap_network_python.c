/* `lumilang.network`: an adapter onto cap_network.h, compiled by cap_python (capability.json `python_source`). @req NET-6 */
#include <string.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "cap_network.h"
#include "cap_network_python.h"

static void store(mp_obj_t dict, qstr key, const char *value)
{
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), mp_obj_new_str(value, strlen(value)));
}

/* lumilang.network.self(): a dict of strings, or None while the panel holds no address. */
static mp_obj_t network_self(void)
{
    cap_network_self_t own;
    if (cap_network_self(&own) != ESP_OK) return mp_const_none;
    mp_obj_t dict = mp_obj_new_dict(4);
    store(dict, MP_QSTR_address, own.address);
    store(dict, MP_QSTR_mask, own.mask);
    store(dict, MP_QSTR_gateway, own.gateway);
    store(dict, MP_QSTR_interface, own.interface);
    return dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(network_self_obj, network_self);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t network_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_network) },
    { MP_ROM_QSTR(MP_QSTR_self), MP_ROM_PTR(&network_self_obj) },
};
static MP_DEFINE_CONST_DICT(network_globals, network_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t network_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &network_globals,
};
