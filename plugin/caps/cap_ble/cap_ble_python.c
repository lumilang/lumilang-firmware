/* `lumilang.ble` for a dev-session script: an adapter onto cap_ble.h and nothing else. cap_python compiles it when the
 * set composes cap_ble (capability.json `python_source`) and lists ble_python_module in `lumilang`. A call answers a
 * value or a negative CAP_BLE_ERR_*, so a radio fault never stops a script. The dicts have the keys and values
 * cap_ble_device_json() and cap_ble_status_json() write, except that byte strings are `bytes`, not hex. @req PLG-109 */
#include <stdio.h>
#include <string.h>

#include "py/obj.h"
#include "py/objlist.h"
#include "py/runtime.h"

#include "cap_ble.h"
#include "cap_ble_python.h"

#define SCRIPT_OWNER "python-session"
#define READ_DEFAULT 8
#define READ_MAX 16   /* devices one read() hands back: a dict each, on the script's heap */

size_t cap_ble_python_release(void) { return cap_ble_release_owner(SCRIPT_OWNER); }

static mp_obj_t answer(int32_t code) { return MP_OBJ_NEW_SMALL_INT(code); }

static void store(mp_obj_t dict, qstr key, mp_obj_t value) { mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value); }

static mp_obj_t text(const char *value) { return mp_obj_new_str(value, strlen(value)); }

static mp_obj_t number(uint32_t value) { return mp_obj_new_int_from_uint(value); }

static mp_obj_t span_bytes(const cap_ble_device_t *device, cap_ble_span_t span)
{
    return mp_obj_new_bytes(device->advert + span.at, span.length);
}

static mp_obj_t uuid_text(const cap_ble_device_t *device, cap_ble_span_t span)
{
    char uuid[37];
    cap_ble_uuid_text(device->advert + span.at, span.length, uuid, sizeof uuid);
    return text(uuid);
}

static mp_obj_t optional(bool present, mp_int_t value) { return present ? mp_obj_new_int(value) : mp_const_none; }

/* @cost O(services + service data + unresolved) per device, each at most 15 */
static mp_obj_t device_dict(const cap_ble_device_t *device)
{
    cap_ble_advert_t advert;
    cap_ble_advert_parse(device->advert, device->advert_length, &advert);
    const uint8_t *address = device->address;
    char printed[18];
    snprintf(printed, sizeof printed, "%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1], address[2], address[3],
             address[4], address[5]);
    mp_obj_t dict = mp_obj_new_dict(19);
    store(dict, MP_QSTR_address, text(printed));
    store(dict, MP_QSTR_address_type, text(cap_ble_address_kind(device)));
    store(dict, MP_QSTR_connectable, mp_obj_new_bool(device->connectable));
    store(dict, MP_QSTR_rssi, MP_OBJ_NEW_SMALL_INT(device->rssi));
    store(dict, MP_QSTR_reports, number(device->reports));
    store(dict, MP_QSTR_first_seen_ms, number(device->first_seen_ms));
    store(dict, MP_QSTR_last_seen_ms, number(device->last_seen_ms));
    store(dict, MP_QSTR_name, device->name_length ? mp_obj_new_str((const char *) device->name, device->name_length)
                                                  : mp_const_none);
    store(dict, MP_QSTR_name_complete, mp_obj_new_bool(device->name_complete));
    mp_obj_t services = mp_obj_new_list(0, NULL);
    for (size_t index = 0; index < advert.service_count; index++) {
        mp_obj_t service = mp_obj_new_dict(2);
        const char *name = cap_ble_service_name(device->advert + advert.services[index].at, advert.services[index].length);
        store(service, MP_QSTR_uuid, uuid_text(device, advert.services[index]));
        store(service, MP_QSTR_name, name ? text(name) : mp_const_none);
        mp_obj_list_append(services, service);
    }
    store(dict, MP_QSTR_services, services);
    store(dict, MP_QSTR_services_complete, mp_obj_new_bool(advert.services_complete));
    mp_obj_t service_data = mp_obj_new_list(0, NULL);
    for (size_t index = 0; index < advert.service_data_count; index++) {
        mp_obj_t entry = mp_obj_new_dict(2);
        store(entry, MP_QSTR_uuid, uuid_text(device, advert.service_data_uuid[index]));
        store(entry, MP_QSTR_data, span_bytes(device, advert.service_data[index]));
        mp_obj_list_append(service_data, entry);
    }
    store(dict, MP_QSTR_service_data, service_data);
    mp_obj_t manufacturer = mp_const_none;
    if (advert.has_manufacturer) {
        manufacturer = mp_obj_new_dict(2);
        store(manufacturer, MP_QSTR_company, MP_OBJ_NEW_SMALL_INT(advert.company));
        store(manufacturer, MP_QSTR_data, span_bytes(device, advert.manufacturer_data));
    }
    store(dict, MP_QSTR_manufacturer, manufacturer);
    store(dict, MP_QSTR_tx_power, optional(advert.has_tx_power, advert.tx_power));
    store(dict, MP_QSTR_appearance, optional(advert.has_appearance, advert.appearance));
    store(dict, MP_QSTR_flags, optional(advert.has_flags, advert.flags));
    mp_obj_t unresolved = mp_obj_new_list(0, NULL);
    for (size_t index = 0; index < advert.unresolved_count; index++)
        mp_obj_list_append(unresolved, MP_OBJ_NEW_SMALL_INT(advert.unresolved[index]));
    store(dict, MP_QSTR_unresolved, unresolved);
    store(dict, MP_QSTR_malformed, mp_obj_new_bool(advert.malformed));
    store(dict, MP_QSTR_advert, mp_obj_new_bytes(device->advert, device->advert_length));
    return dict;
}

static mp_obj_t status_dict(const cap_ble_scan_status_t *status)
{
    mp_obj_t dict = mp_obj_new_dict(16);
    store(dict, MP_QSTR_scan, number((uint32_t) status->scan));
    store(dict, MP_QSTR_state, text(cap_ble_state_name(status->state)));
    store(dict, MP_QSTR_end, text(cap_ble_end_name(status->end)));
    store(dict, MP_QSTR_stack_code, mp_obj_new_int(status->stack_code));
    store(dict, MP_QSTR_duration_ms, number(status->duration_ms));
    store(dict, MP_QSTR_elapsed_ms, number(status->elapsed_ms));
    store(dict, MP_QSTR_remaining_ms, number(status->remaining_ms));
    store(dict, MP_QSTR_min_rssi, MP_OBJ_NEW_SMALL_INT(status->min_rssi));
    store(dict, MP_QSTR_device_count, number(status->devices));
    store(dict, MP_QSTR_reports, number(status->reports));
    store(dict, MP_QSTR_reports_dropped, number(status->reports_dropped));
    store(dict, MP_QSTR_reports_weak, number(status->reports_weak));
    store(dict, MP_QSTR_head, number(status->head));
    return dict;
}

/* lumilang.ble.scan(duration_ms, min_rssi=-127): the scan id, or a code. */
static mp_obj_t ble_scan(size_t count, const mp_obj_t *arguments)
{
    mp_int_t duration = mp_obj_get_int(arguments[0]);
    mp_int_t min_rssi = count > 1 ? mp_obj_get_int(arguments[1]) : -127;
    if (duration <= 0 || duration > (mp_int_t) CAP_BLE_SCAN_MAX_MS || min_rssi < -127 || min_rssi > 127)
        return answer(CAP_BLE_ERR_ARGUMENT);
    cap_ble_scan_request_t request = {(uint32_t) duration, (int8_t) min_rssi};
    return answer(cap_ble_scan_start(&request, SCRIPT_OWNER));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_scan_obj, 1, 2, ble_scan);   // namecheck: ok MicroPython's macro

/* lumilang.ble.stop(scan): 0, or a code. */
static mp_obj_t ble_stop(mp_obj_t scan) { return answer(cap_ble_scan_stop((int32_t) mp_obj_get_int(scan), SCRIPT_OWNER)); }
static MP_DEFINE_CONST_FUN_OBJ_1(ble_stop_obj, ble_stop);   // namecheck: ok MicroPython's macro

/* lumilang.ble.status(): the latest scan's state and counters, as a dict. */
static mp_obj_t ble_status(void)
{
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    return status_dict(&status);
}
static MP_DEFINE_CONST_FUN_OBJ_0(ble_status_obj, ble_status);   // namecheck: ok MicroPython's macro

/* lumilang.ble.read(scan, since=0, limit=8): the status dict plus `devices` (changed after `since`, oldest change first,
 * at most `limit` up to 16), `next` (the cursor to pass next) and `more`; or a code. */
static mp_obj_t ble_read(size_t count, const mp_obj_t *arguments)
{
    int32_t scan = (int32_t) mp_obj_get_int(arguments[0]);
    mp_int_t since = count > 1 ? mp_obj_get_int(arguments[1]) : 0;
    mp_int_t limit = count > 2 ? mp_obj_get_int(arguments[2]) : READ_DEFAULT;
    if (since < 0 || limit < 1 || limit > READ_MAX) return answer(CAP_BLE_ERR_ARGUMENT);
    mp_obj_t devices = mp_obj_new_list(0, NULL);
    uint32_t cursor = (uint32_t) since;
    for (mp_int_t index = 0; index < limit; index++) {
        cap_ble_device_t device;
        int32_t read = cap_ble_scan_read(scan, cursor, &device, 1, &cursor);
        if (read < 0) return answer(read);
        if (read == 0) break;
        mp_obj_list_append(devices, device_dict(&device));
    }
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    mp_obj_t page = status_dict(&status);
    store(page, MP_QSTR_devices, devices);
    store(page, MP_QSTR_next, number(cursor));
    store(page, MP_QSTR_more, mp_obj_new_bool(status.scan == scan && status.head > cursor));
    return page;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_read_obj, 1, 3, ble_read);   // namecheck: ok MicroPython's macro

static mp_obj_t ble_error_name(mp_obj_t code) { return text(cap_ble_error_name((int32_t) mp_obj_get_int(code))); }
static MP_DEFINE_CONST_FUN_OBJ_1(ble_error_name_obj, ble_error_name);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t ble_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_ble) },
    { MP_ROM_QSTR(MP_QSTR_scan), MP_ROM_PTR(&ble_scan_obj) },
    { MP_ROM_QSTR(MP_QSTR_stop), MP_ROM_PTR(&ble_stop_obj) },
    { MP_ROM_QSTR(MP_QSTR_status), MP_ROM_PTR(&ble_status_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&ble_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_error_name), MP_ROM_PTR(&ble_error_name_obj) },
};
static MP_DEFINE_CONST_DICT(ble_globals, ble_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t ble_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &ble_globals,
};
