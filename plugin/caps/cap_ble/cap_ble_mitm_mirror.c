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
    }
    return 0;
}
