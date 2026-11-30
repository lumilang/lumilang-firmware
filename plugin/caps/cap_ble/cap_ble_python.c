/* `lumilang.ble` for a dev-session script: an adapter onto cap_ble.h and nothing else. cap_python compiles it when the
 * set composes cap_ble (capability.json `python_source`) and lists ble_python_module in `lumilang`. A call answers a
 * value or a negative CAP_BLE_ERR_*, so a radio fault never stops a script. The dicts have the keys and values
 * cap_ble's JSON writers write, except that byte strings are `bytes`, not hex. A connection's calls wait (bounded,
 * through python_dev_wait, so PYSTOP still ends the run) for the answer the C API gives later. @req PLG-109 @req PLG-110 */
#include <stdio.h>
#include <string.h>

#include "py/obj.h"
#include "py/objlist.h"
#include "py/runtime.h"

#include "cap_ble.h"
#include "cap_ble_python.h"
#include "python_dev.h"

#define SCRIPT_OWNER "python-session"
#define READ_DEFAULT 8
#define READ_MAX 16   /* devices or notifications one read() or notifications() hands back: a dict each */
#define LINK_WAIT_MAX_MS 14000u   /* connect() returns its status by then, under the dev session's 15 s call bound */

static cap_ble_grant_t s_grant;
static bool s_granted;

size_t cap_ble_python_release(void) { return cap_ble_release_owner(SCRIPT_OWNER); }

int32_t cap_ble_python_grant(const char *text)
{
    s_granted = text && cap_ble_grant_parse(text, SCRIPT_OWNER, &s_grant) == 0;
    return !text || s_granted ? 0 : CAP_BLE_ERR_ARGUMENT;
}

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
    store(dict, MP_QSTR_response, mp_obj_new_bytes(device->response, device->response_length));
    return dict;
}

static mp_obj_t status_dict(const cap_ble_scan_status_t *status)
{
    mp_obj_t dict = mp_obj_new_dict(17);
    store(dict, MP_QSTR_scan, number((uint32_t) status->scan));
    store(dict, MP_QSTR_state, text(cap_ble_state_name(status->state)));
    store(dict, MP_QSTR_end, text(cap_ble_end_name(status->end)));
    store(dict, MP_QSTR_stack_code, mp_obj_new_int(status->stack_code));
    store(dict, MP_QSTR_duration_ms, number(status->duration_ms));
    store(dict, MP_QSTR_elapsed_ms, number(status->elapsed_ms));
    store(dict, MP_QSTR_remaining_ms, number(status->remaining_ms));
    store(dict, MP_QSTR_min_rssi, MP_OBJ_NEW_SMALL_INT(status->min_rssi));
    store(dict, MP_QSTR_mode, text(cap_ble_scan_mode_name(status->mode)));
    store(dict, MP_QSTR_device_count, number(status->devices));
    store(dict, MP_QSTR_reports, number(status->reports));
    store(dict, MP_QSTR_reports_dropped, number(status->reports_dropped));
    store(dict, MP_QSTR_reports_weak, number(status->reports_weak));
    store(dict, MP_QSTR_head, number(status->head));
    return dict;
}

/* lumilang.ble.scan(duration_ms, min_rssi=-127, mode="passive"): the scan id, or a code; "active" sends scan requests. */
static mp_obj_t ble_scan(size_t count, const mp_obj_t *arguments)
{
    mp_int_t duration = mp_obj_get_int(arguments[0]);
    mp_int_t min_rssi = count > 1 ? mp_obj_get_int(arguments[1]) : -127;
    int32_t mode = cap_ble_scan_mode_parse(count > 2 ? mp_obj_str_get_str(arguments[2]) : "passive");
    if (duration <= 0 || duration > (mp_int_t) CAP_BLE_SCAN_MAX_MS || min_rssi < -127 || min_rssi > 127 || mode < 0)
        return answer(CAP_BLE_ERR_ARGUMENT);
    cap_ble_scan_request_t request = {(uint32_t) duration, (int8_t) min_rssi, (cap_ble_scan_mode_t) mode};
    return answer(cap_ble_scan_start(&request, SCRIPT_OWNER));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_scan_obj, 1, 3, ble_scan);   // namecheck: ok MicroPython's macro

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

/* ------------------------------------------------------------------------------- the connection (PLG-110) -- */

static mp_obj_t value_bytes(const uint8_t *value, uint16_t length)
{
    return mp_obj_new_bytes(value, length < CAP_BLE_VALUE_MAX ? length : CAP_BLE_VALUE_MAX);
}

static mp_obj_t uuid_of(const cap_ble_uuid_t *uuid)
{
    char printed[37];
    cap_ble_uuid_text(uuid->bytes, uuid->length, printed, sizeof printed);
    return text(printed);
}

static mp_obj_t name_or_none(const char *name) { return name ? text(name) : mp_const_none; }

static mp_obj_t characteristic_dict(const cap_ble_characteristic_t *characteristic, const cap_ble_service_t *service)
{
    static const char *const PROPERTIES[] = {"broadcast", "read", "write-no-response", "write", "notify", "indicate",
                                             "signed-write", "extended"};
    mp_obj_t dict = mp_obj_new_dict(7);
    store(dict, MP_QSTR_service, uuid_of(&service->uuid));
    store(dict, MP_QSTR_uuid, uuid_of(&characteristic->uuid));
    store(dict, MP_QSTR_name, name_or_none(cap_ble_characteristic_name(characteristic->uuid.bytes, characteristic->uuid.length)));
    store(dict, MP_QSTR_handle, MP_OBJ_NEW_SMALL_INT(characteristic->value_handle));
    mp_obj_t properties = mp_obj_new_list(0, NULL);
    for (size_t bit = 0; bit < 8; bit++) {
        if (characteristic->properties & (1u << bit)) mp_obj_list_append(properties, text(PROPERTIES[bit]));
    }
    store(dict, MP_QSTR_properties, properties);
    store(dict, MP_QSTR_subscribable, mp_obj_new_bool(characteristic->configuration_handle != 0));
    store(dict, MP_QSTR_subscribed, text(cap_ble_subscribe_name(characteristic->subscribed)));
    return dict;
}

/* @cost O(services * characteristics): each service's characteristics found by a pass over all of them */
static mp_obj_t services_list(int32_t connection)
{
    mp_obj_t services = mp_obj_new_list(0, NULL);
    cap_ble_service_t service;
    cap_ble_characteristic_t characteristic;
    for (size_t index = 0; cap_ble_services_read(connection, index, &service, 1) == 1; index++) {
        mp_obj_t dict = mp_obj_new_dict(6);
        store(dict, MP_QSTR_uuid, uuid_of(&service.uuid));
        store(dict, MP_QSTR_name, name_or_none(cap_ble_service_name(service.uuid.bytes, service.uuid.length)));
        store(dict, MP_QSTR_start_handle, MP_OBJ_NEW_SMALL_INT(service.start_handle));
        store(dict, MP_QSTR_end_handle, MP_OBJ_NEW_SMALL_INT(service.end_handle));
        store(dict, MP_QSTR_granted, mp_obj_new_bool(service.granted));
        mp_obj_t characteristics = mp_obj_new_list(0, NULL);
        for (size_t at = 0; cap_ble_characteristics_read(connection, at, &characteristic, 1) == 1; at++) {
            if (characteristic.service == index) mp_obj_list_append(characteristics, characteristic_dict(&characteristic, &service));
        }
        store(dict, MP_QSTR_characteristics, characteristics);
        mp_obj_list_append(services, dict);
    }
    return services;
}

/* The latest connection's status as a dict, with `services` once it was ready. */
static mp_obj_t link_dict(void)
{
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    cap_ble_device_t kind = {.address_type = status.address_type};
    memcpy(kind.address, status.address, 6);
    char printed[18];
    snprintf(printed, sizeof printed, "%02x:%02x:%02x:%02x:%02x:%02x", status.address[0], status.address[1],
             status.address[2], status.address[3], status.address[4], status.address[5]);
    mp_obj_t dict = mp_obj_new_dict(20);
    store(dict, MP_QSTR_connection, number((uint32_t) status.connection));
    store(dict, MP_QSTR_state, text(cap_ble_link_state_name(status.state)));
    store(dict, MP_QSTR_end, text(cap_ble_link_end_name(status.end)));
    store(dict, MP_QSTR_stack_code, mp_obj_new_int(status.stack_code));
    store(dict, MP_QSTR_address, text(printed));
    store(dict, MP_QSTR_address_type, text(status.connection ? cap_ble_address_kind(&kind) : ""));
    store(dict, MP_QSTR_mtu, MP_OBJ_NEW_SMALL_INT(status.mtu));
    store(dict, MP_QSTR_elapsed_ms, number(status.elapsed_ms));
    store(dict, MP_QSTR_service_count, number(status.services));
    store(dict, MP_QSTR_services_unlisted, number(status.services_unlisted));
    store(dict, MP_QSTR_characteristic_count, number(status.characteristics));
    store(dict, MP_QSTR_characteristics_unlisted, number(status.characteristics_unlisted));
    store(dict, MP_QSTR_notifications, number(status.notifications));
    store(dict, MP_QSTR_notifications_dropped, number(status.notifications_dropped));
    store(dict, MP_QSTR_notifications_unknown, number(status.notifications_unknown));
    store(dict, MP_QSTR_head, number(status.head));
    store(dict, MP_QSTR_operation, number((uint32_t) status.operation));
    store(dict, MP_QSTR_operation_state, text(cap_ble_operation_state_name(status.operation_state)));
    bool listed = status.state == CAP_BLE_LINK_READY || (status.state == CAP_BLE_LINK_ENDED && status.services);
    store(dict, MP_QSTR_services, listed ? services_list(status.connection) : mp_obj_new_list(0, NULL));
    return dict;
}

static mp_obj_t operation_dict(const cap_ble_operation_t *operation)
{
    mp_obj_t dict = mp_obj_new_dict(10);
    store(dict, MP_QSTR_operation, number((uint32_t) operation->operation));
    store(dict, MP_QSTR_kind, text(cap_ble_operation_kind_name(operation->kind)));
    store(dict, MP_QSTR_state, text(cap_ble_operation_state_name(operation->state)));
    store(dict, MP_QSTR_error, text(operation->error ? cap_ble_error_name(operation->error) : ""));
    store(dict, MP_QSTR_att_error, MP_OBJ_NEW_SMALL_INT(operation->att_error));
    store(dict, MP_QSTR_handle, MP_OBJ_NEW_SMALL_INT(operation->handle));
    store(dict, MP_QSTR_elapsed_ms, number(operation->elapsed_ms));
    store(dict, MP_QSTR_length, MP_OBJ_NEW_SMALL_INT(operation->length));
    store(dict, MP_QSTR_truncated, mp_obj_new_bool(operation->truncated));
    bool read = operation->kind == CAP_BLE_OPERATION_READ && operation->state == CAP_BLE_OPERATION_DONE;
    store(dict, MP_QSTR_value, read ? value_bytes(operation->value, operation->length) : mp_const_none);
    return dict;
}

/* What a wait polls: a connection out of connecting and discovering, an operation ended, a notification past a cursor. */
typedef struct {
    int32_t connection, operation;
    uint32_t since;
} awaited_t;

static bool link_settled(void *context)
{
    const awaited_t *awaited = context;
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    return status.connection != awaited->connection ||
           (status.state != CAP_BLE_LINK_CONNECTING && status.state != CAP_BLE_LINK_DISCOVERING);
}

static bool operation_settled(void *context)
{
    const awaited_t *awaited = context;
    cap_ble_operation_t result;
    return cap_ble_operation_result(awaited->connection, awaited->operation, &result) < 0 ||
           result.state != CAP_BLE_OPERATION_PENDING;
}

static bool notification_arrived(void *context)
{
    const awaited_t *awaited = context;
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    return status.connection != awaited->connection || status.head > awaited->since || status.state == CAP_BLE_LINK_ENDED;
}

/* Waits up to `bound_ms` for `ready`; the bound running out is an answer, a stop ends the run. */
static void wait_for(bool (*ready)(void *context), awaited_t *awaited, uint32_t bound_ms, const char *what)
{
    dev_wait_t outcome = python_dev_wait(ready, awaited, bound_ms < PYTHON_DEV_CALL_MS ? bound_ms : PYTHON_DEV_CALL_MS);
    if (outcome != DEV_OK && outcome != DEV_BUDGET) python_dev_waited(outcome, what);
}

/* lumilang.ble.connect(address=None, timeout_ms=5000): waits for ready or the end, then the connection dict; or a code. */
static mp_obj_t ble_connect(size_t count, const mp_obj_t *arguments)
{
    uint8_t address[6];
    bool addressed = count > 0 && arguments[0] != mp_const_none;
    if (addressed) {
        const char *printed = mp_obj_str_get_str(arguments[0]);
        unsigned bytes[6];
        char end;
        if (sscanf(printed, "%2x:%2x:%2x:%2x:%2x:%2x%c", &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4],
                   &bytes[5], &end) != 6)
            return answer(CAP_BLE_ERR_ARGUMENT);
        for (size_t index = 0; index < 6; index++) address[index] = (uint8_t) bytes[index];
    }
    mp_int_t timeout = count > 1 ? mp_obj_get_int(arguments[1]) : (mp_int_t) CAP_BLE_CONNECT_DEFAULT_MS;
    if (timeout < 1 || timeout > (mp_int_t) CAP_BLE_CONNECT_MAX_MS) return answer(CAP_BLE_ERR_ARGUMENT);
    if (!s_granted) return answer(CAP_BLE_ERR_NOT_GRANTED);
    int32_t connection = cap_ble_connect(&s_grant, addressed ? address : NULL, (uint32_t) timeout);
    if (connection < 0) return answer(connection);
    awaited_t awaited = {.connection = connection};
    wait_for(link_settled, &awaited, LINK_WAIT_MAX_MS, "ble.connect()");
    return link_dict();
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_connect_obj, 0, 2, ble_connect);   // namecheck: ok MicroPython's macro

/* lumilang.ble.connection(): the latest connection's dict. */
static mp_obj_t ble_connection(void) { return link_dict(); }
static MP_DEFINE_CONST_FUN_OBJ_0(ble_connection_obj, ble_connection);   // namecheck: ok MicroPython's macro

/* lumilang.ble.disconnect(connection): 0, or a code. */
static mp_obj_t ble_disconnect(mp_obj_t connection)
{
    return answer(cap_ble_disconnect((int32_t) mp_obj_get_int(connection), SCRIPT_OWNER));
}
static MP_DEFINE_CONST_FUN_OBJ_1(ble_disconnect_obj, ble_disconnect);   // namecheck: ok MicroPython's macro

/* An operation begun (or its refusal), waited for, as its dict. */
static mp_obj_t operation_answer(int32_t connection, int32_t operation, const char *what)
{
    if (operation < 0) return answer(operation);
    awaited_t awaited = {.connection = connection, .operation = operation};
    wait_for(operation_settled, &awaited, CAP_BLE_OPERATION_MAX_MS + 500u, what);
    cap_ble_operation_t result;
    int32_t found = cap_ble_operation_result(connection, operation, &result);
    return found < 0 ? answer(found) : operation_dict(&result);
}

static uint16_t handle_of(mp_obj_t handle)
{
    mp_int_t value = mp_obj_get_int(handle);
    return value < 1 || value > 0xFFFF ? 0 : (uint16_t) value;   /* 0 is no characteristic's: HANDLE */
}

/* lumilang.ble.read_value(connection, handle): the operation dict, `value` bytes once done; or a code. */
static mp_obj_t ble_read_value(mp_obj_t connection, mp_obj_t handle)
{
    int32_t link = (int32_t) mp_obj_get_int(connection);
    return operation_answer(link, cap_ble_value_read(link, handle_of(handle), SCRIPT_OWNER), "ble.read_value()");
}
static MP_DEFINE_CONST_FUN_OBJ_2(ble_read_value_obj, ble_read_value);   // namecheck: ok MicroPython's macro

/* lumilang.ble.write_value(connection, handle, data, response=True): the operation dict; or a code. */
static mp_obj_t ble_write_value(size_t count, const mp_obj_t *arguments)
{
    int32_t link = (int32_t) mp_obj_get_int(arguments[0]);
    uint16_t handle = handle_of(arguments[1]);
    bool response = count < 4 || mp_obj_is_true(arguments[3]);
    mp_buffer_info_t data;   /* taken after every __int__ and __bool__: no pointer into a script object is held while one runs */
    mp_get_buffer_raise(arguments[2], &data, MP_BUFFER_READ);
    return operation_answer(link, cap_ble_value_write(link, handle, data.buf, data.len, response, SCRIPT_OWNER),
                            "ble.write_value()");
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_write_value_obj, 3, 4, ble_write_value);   // namecheck: ok MicroPython's macro

/* lumilang.ble.subscribe(connection, handle, mode='notify'): 'notify', 'indicate' or 'off'; the operation dict, or a code. */
static mp_obj_t ble_subscribe(size_t count, const mp_obj_t *arguments)
{
    int32_t link = (int32_t) mp_obj_get_int(arguments[0]);
    const char *mode = count > 2 ? mp_obj_str_get_str(arguments[2]) : "notify";
    int found = -1;
    for (int index = 0; index < 3; index++) found = strcmp(mode, cap_ble_subscribe_name((cap_ble_subscribe_t) index)) ? found : index;
    if (found < 0) return answer(CAP_BLE_ERR_ARGUMENT);
    return operation_answer(link, cap_ble_subscribe(link, handle_of(arguments[1]), (cap_ble_subscribe_t) found, SCRIPT_OWNER),
                            "ble.subscribe()");
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_subscribe_obj, 2, 3, ble_subscribe);   // namecheck: ok MicroPython's macro

/* lumilang.ble.notifications(connection, since=0, limit=8, wait_ms=0): the connection dict plus `notifications`, `next`,
 * `more` and `skipped`; wait_ms (up to 10000) waits for one after `since` or the end. Or a code. */
static mp_obj_t ble_notifications(size_t count, const mp_obj_t *arguments)
{
    int32_t link = (int32_t) mp_obj_get_int(arguments[0]);
    mp_int_t since = count > 1 ? mp_obj_get_int(arguments[1]) : 0;
    mp_int_t limit = count > 2 ? mp_obj_get_int(arguments[2]) : READ_DEFAULT;
    mp_int_t wait = count > 3 ? mp_obj_get_int(arguments[3]) : 0;
    if (since < 0 || limit < 1 || limit > READ_MAX || wait < 0 || wait > (mp_int_t) CAP_BLE_OPERATION_MAX_MS)
        return answer(CAP_BLE_ERR_ARGUMENT);
    awaited_t awaited = {.connection = link, .since = (uint32_t) since};
    if (wait) wait_for(notification_arrived, &awaited, (uint32_t) wait, "ble.notifications()");
    mp_obj_t notifications = mp_obj_new_list(0, NULL);
    uint32_t cursor = (uint32_t) since, skipped = 0;
    for (mp_int_t index = 0; index < limit; index++) {
        cap_ble_notification_t notification;
        uint32_t gap = 0;
        int32_t read = cap_ble_notifications_read(link, cursor, &notification, 1, &cursor, &gap);
        if (read < 0) return answer(read);
        skipped += gap;
        if (read == 0) break;
        mp_obj_t entry = mp_obj_new_dict(7);
        store(entry, MP_QSTR_sequence, number(notification.sequence));
        store(entry, MP_QSTR_handle, MP_OBJ_NEW_SMALL_INT(notification.handle));
        store(entry, MP_QSTR_kind, text(notification.indication ? "indicate" : "notify"));
        store(entry, MP_QSTR_at_ms, number(notification.at_ms));
        store(entry, MP_QSTR_length, MP_OBJ_NEW_SMALL_INT(notification.length));
        store(entry, MP_QSTR_truncated, mp_obj_new_bool(notification.truncated));
        store(entry, MP_QSTR_value, value_bytes(notification.value, notification.length));
        mp_obj_list_append(notifications, entry);
    }
    mp_obj_t page = link_dict();
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    store(page, MP_QSTR_notifications, notifications);
    store(page, MP_QSTR_next, number(cursor));
    store(page, MP_QSTR_more, mp_obj_new_bool(status.connection == link && status.head > cursor));
    store(page, MP_QSTR_skipped, number(skipped));
    return page;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(ble_notifications_obj, 1, 4, ble_notifications);   // namecheck: ok MicroPython's macro

static mp_obj_t ble_error_name(mp_obj_t code) { return text(cap_ble_error_name((int32_t) mp_obj_get_int(code))); }
static MP_DEFINE_CONST_FUN_OBJ_1(ble_error_name_obj, ble_error_name);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t ble_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_ble) },
    { MP_ROM_QSTR(MP_QSTR_scan), MP_ROM_PTR(&ble_scan_obj) },
    { MP_ROM_QSTR(MP_QSTR_stop), MP_ROM_PTR(&ble_stop_obj) },
    { MP_ROM_QSTR(MP_QSTR_status), MP_ROM_PTR(&ble_status_obj) },
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&ble_read_obj) },
    { MP_ROM_QSTR(MP_QSTR_error_name), MP_ROM_PTR(&ble_error_name_obj) },
    { MP_ROM_QSTR(MP_QSTR_connect), MP_ROM_PTR(&ble_connect_obj) },
    { MP_ROM_QSTR(MP_QSTR_connection), MP_ROM_PTR(&ble_connection_obj) },
    { MP_ROM_QSTR(MP_QSTR_disconnect), MP_ROM_PTR(&ble_disconnect_obj) },
    { MP_ROM_QSTR(MP_QSTR_read_value), MP_ROM_PTR(&ble_read_value_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_value), MP_ROM_PTR(&ble_write_value_obj) },
    { MP_ROM_QSTR(MP_QSTR_subscribe), MP_ROM_PTR(&ble_subscribe_obj) },
    { MP_ROM_QSTR(MP_QSTR_notifications), MP_ROM_PTR(&ble_notifications_obj) },
};
static MP_DEFINE_CONST_DICT(ble_globals, ble_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t ble_python_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &ble_globals,
};
