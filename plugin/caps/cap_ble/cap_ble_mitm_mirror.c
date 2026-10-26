/* Builds a bounded mirror plan, platform-free: no radio call, no NimBLE type. @req PLG-111 */
#include "cap_ble_mitm_mirror.h"

int32_t cap_ble_mitm_plan(const cap_ble_service_t *services, size_t service_count,
                          const cap_ble_characteristic_t *characteristics, size_t characteristic_count,
                          cap_ble_mitm_mirror_t *out)
{
    if (!services || !characteristics || !out) return CAP_BLE_ERR_ARGUMENT;
    *out = (cap_ble_mitm_mirror_t) {0};
    int mirrored_service = -1;   /* the first granted service found: v1 mirrors one service, refuses a second */
    for (size_t index = 0; index < characteristic_count; index++) {
        const cap_ble_characteristic_t *characteristic = &characteristics[index];
        if (characteristic->service >= service_count || !services[characteristic->service].granted) continue;
        if (mirrored_service < 0) mirrored_service = characteristic->service;
        /* a second granted service, or more characteristics than the bound: refused, never silently dropped. */
        if (characteristic->service != mirrored_service || out->characteristic_count == CAP_BLE_MITM_CHARACTERISTICS_MAX)
            return CAP_BLE_ERR_TOO_LONG;
        cap_ble_mitm_characteristic_t *mirror = &out->characteristics[out->characteristic_count++];
        mirror->service_uuid = services[characteristic->service].uuid;
        mirror->uuid = characteristic->uuid;
        mirror->properties = characteristic->properties;
        mirror->real_value_handle = characteristic->value_handle;
    }
    return 0;
}

int32_t cap_ble_mitm_plan_from_connection(int32_t connection, cap_ble_mitm_mirror_t *out)
{
    cap_ble_link_status_t status;
    int32_t refused = cap_ble_link_status(&status);
    if (refused) return refused;
    if (status.connection != connection) return CAP_BLE_ERR_CONNECTION;
    if (status.state != CAP_BLE_LINK_READY) return CAP_BLE_ERR_NOT_READY;
    cap_ble_service_t services[CAP_BLE_GATT_SERVICES_MAX];
    cap_ble_characteristic_t characteristics[CAP_BLE_CHARACTERISTICS_MAX];
    int32_t service_count = cap_ble_services_read(connection, 0, services, CAP_BLE_GATT_SERVICES_MAX);
    if (service_count < 0) return service_count;
    int32_t characteristic_count =
        cap_ble_characteristics_read(connection, 0, characteristics, CAP_BLE_CHARACTERISTICS_MAX);
    if (characteristic_count < 0) return characteristic_count;
    return cap_ble_mitm_plan(services, (size_t) service_count, characteristics, (size_t) characteristic_count, out);
}
