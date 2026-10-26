#pragma once
/* A bounded mirror plan built from a real peripheral's discovered GATT table (PLG-110's own
 * cap_ble_services_read/cap_ble_characteristics_read), to register as the panel's own peripheral role (PLG-111):
 * a table past the bound is refused by name, never truncated or silently dropped. Platform-free;
 * cap_ble_mitm_mirror_nimble.c is the NimBLE side that registers a built plan. @req PLG-111 */
#include <stddef.h>
#include <stdint.h>

#include "cap_ble.h"

#define CAP_BLE_MITM_CHARACTERISTICS_MAX 4u   /* measured on esp32s3, benchmarks/ble-mitm-mirror.yml */

typedef struct {
    cap_ble_uuid_t service_uuid;
    cap_ble_uuid_t uuid;
    uint8_t properties;        /* CAP_BLE_PROPERTY_* */
    uint16_t real_value_handle;   /* the real peripheral's own value handle: what the relay reads and writes */
} cap_ble_mitm_characteristic_t;

typedef struct {
    cap_ble_mitm_characteristic_t characteristics[CAP_BLE_MITM_CHARACTERISTICS_MAX];
    uint8_t characteristic_count;
} cap_ble_mitm_mirror_t;

/* `services`/`characteristics` as PLG-110's own discovery left them: the plan mirrors every characteristic of the
 * first granted service (cap_ble_service_t.granted); a second granted service, or more than
 * CAP_BLE_MITM_CHARACTERISTICS_MAX characteristics, both refuse CAP_BLE_ERR_TOO_LONG rather than mirror part of
 * the table. 0 on success, or CAP_BLE_ERR_ARGUMENT, CAP_BLE_ERR_TOO_LONG. */
int32_t cap_ble_mitm_plan(const cap_ble_service_t *services, size_t service_count,
                          const cap_ble_characteristic_t *characteristics, size_t characteristic_count,
                          cap_ble_mitm_mirror_t *out);

/* `connection`'s own services and characteristics (PLG-110's cap_ble_services_read/cap_ble_characteristics_read),
 * read and planned in one call: CAP_BLE_ERR_NOT_READY before the link reaches READY (so a link that ends for
 * pairing or encryption, PLG-112, never reaches a plan at all), else cap_ble_mitm_plan's own answer. */
int32_t cap_ble_mitm_plan_from_connection(int32_t connection, cap_ble_mitm_mirror_t *out);

/* NimBLE-only: builds and registers `plan` as the peripheral role's GATT table (CONFIG_BT_NIMBLE_DYNAMIC_SERVICE);
 * 0, or NimBLE's own refusal code. cap_ble_mitm_mirror_nimble.c; no host double, no host test reaches it. */
int cap_ble_mitm_mirror_register(const cap_ble_mitm_mirror_t *plan);
