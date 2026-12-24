/* `lumilang.ssdp`: an adapter onto cap_ssdp.h, compiled by cap_python (capability.json `python_source`). @req PLG-116 */
#include <string.h>

#include "py/nlr.h"
#include "py/obj.h"
#include "py/runtime.h"

#include "cap_ssdp.h"
#include "cap_ssdp_python.h"
#include "python_lumilang_core.h"
#include "python_vm.h"

#define SSDP_PYTHON_TARGET_MAX 128

typedef struct {
    mp_obj_t list;
    void *raised;
} search_t;

/* Allocating here may raise; caught so cap_ssdp_search() still closes its socket. */
static bool found(const char *location, const char *unique_service_name, void *data)
{
    search_t *search = data;
    nlr_buf_t frame;
    if (nlr_push(&frame) != 0) {
        search->raised = frame.ret_val;
        return false;
    }
    mp_obj_t pair[2] = { python_device_text(location, strlen(location), false),
                         python_device_text(unique_service_name, strlen(unique_service_name), false) };
    mp_obj_list_append(search->list, mp_obj_new_tuple(2, pair));
    nlr_pop();
    size_t count;
    mp_obj_t *items;
    mp_obj_list_get(search->list, &count, &items);
    return count < CAP_SSDP_MAX_SOURCES;
}

/* lumilang.ssdp.search(st, timeout_ms=2000): [(location, usn), ...], one per responder. */
static mp_obj_t ssdp_search(size_t count, const mp_obj_t *arguments)
{
    mp_int_t timeout_ms = count > 1 ? mp_obj_get_int(arguments[1]) : 2000;
    size_t target_length;
    const char *target = mp_obj_str_get_data(arguments[0], &target_length);   /* after timeout_ms's __int__, script code */
    if (target_length == 0 || target_length > SSDP_PYTHON_TARGET_MAX || memchr(target, '\r', target_length)
        || memchr(target, '\n', target_length)) {
        mp_raise_ValueError(MP_ERROR_TEXT("ssdp: st is 1..128 bytes on one line"));
    }
    if (timeout_ms < 100 || timeout_ms > 5000) mp_raise_ValueError(MP_ERROR_TEXT("ssdp: timeout_ms is 100..5000"));
    python_budget_poll();   /* a stopped run starts no search: straight-line calls never reach the VM hook */
    search_t search = { mp_obj_new_list(0, NULL), NULL };
    python_run_hold(true);   /* found() allocates while the search holds its socket: a failed check there reboots */
    esp_err_t result = cap_ssdp_search(target, (int) timeout_ms, found, &search);
    python_run_hold(false);
    if (search.raised) nlr_raise(MP_OBJ_FROM_PTR(search.raised));
    if (result != ESP_OK && result != ESP_ERR_NOT_FOUND) {
        mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("ssdp: no network, or no route for the M-SEARCH"));
    }
    return search.list;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ssdp_search_obj, 1, 2, ssdp_search);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t ssdp_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_ssdp) },
    { MP_ROM_QSTR(MP_QSTR_search), MP_ROM_PTR(&ssdp_search_obj) },
};
static MP_DEFINE_CONST_DICT(ssdp_globals, ssdp_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t ssdp_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &ssdp_globals,
};
