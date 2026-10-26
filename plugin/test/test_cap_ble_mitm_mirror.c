/* @req PLG-111
 *
 * cap_ble_mitm_plan's bounded table builder, over a fake discovered service/characteristic table - no radio, no
 * NimBLE: the first granted service's characteristics are mirrored in order; a second granted service, or more
 * characteristics than the bound, both refuse rather than mirror part of the table.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ble_mitm_mirror test_cap_ble_mitm_mirror.c \
 *        ../caps/cap_ble/cap_ble_mitm_mirror.c -I../caps/cap_ble/include
 */
#include <stdio.h>
#include <string.h>

#include "cap_ble.h"
#include "cap_ble_mitm_mirror.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static cap_ble_uuid_t uuid16(uint16_t value)
{
    cap_ble_uuid_t uuid = {.length = 2};
    uuid.bytes[0] = (uint8_t) value;
    uuid.bytes[1] = (uint8_t) (value >> 8);
    return uuid;
}

static void mirrors_one_granted_services_characteristics(void)
{
    cap_ble_service_t services[2] = {
        {.uuid = uuid16(0x180f), .granted = true},
        {.uuid = uuid16(0x1810), .granted = false},
    };
    cap_ble_characteristic_t characteristics[2] = {
        {.uuid = uuid16(0x2a19), .service = 0, .properties = CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY},
        {.uuid = uuid16(0x2a5f), .service = 1, .properties = CAP_BLE_PROPERTY_READ},   /* the ungranted service */
    };
    cap_ble_mitm_mirror_t plan;
    int32_t code = cap_ble_mitm_plan(services, 2, characteristics, 2, &plan);
    ok(code == 0 && plan.characteristic_count == 1 && plan.characteristics[0].uuid.bytes[0] == 0x19 &&
           plan.characteristics[0].service_uuid.bytes[0] == 0x0f &&
           plan.characteristics[0].properties == (CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY),
       "the granted service's characteristic is mirrored with its own UUID, service UUID and properties");
}

static void refuses_a_second_granted_service(void)
{
    cap_ble_service_t services[2] = {
        {.uuid = uuid16(0x180f), .granted = true},
        {.uuid = uuid16(0x1810), .granted = true},
    };
    cap_ble_characteristic_t characteristics[2] = {
        {.uuid = uuid16(0x2a19), .service = 0, .properties = CAP_BLE_PROPERTY_READ},
        {.uuid = uuid16(0x2a5f), .service = 1, .properties = CAP_BLE_PROPERTY_READ},
    };
    cap_ble_mitm_mirror_t plan;
    ok(cap_ble_mitm_plan(services, 2, characteristics, 2, &plan) == CAP_BLE_ERR_TOO_LONG,
       "a second granted service is refused, not mirrored in part");
}

static void refuses_past_the_characteristic_bound(void)
{
    cap_ble_service_t services[1] = {{.uuid = uuid16(0x180f), .granted = true}};
    cap_ble_characteristic_t characteristics[CAP_BLE_MITM_CHARACTERISTICS_MAX + 1];
    for (size_t index = 0; index < CAP_BLE_MITM_CHARACTERISTICS_MAX + 1; index++)
        characteristics[index] = (cap_ble_characteristic_t) {.uuid = uuid16((uint16_t) (0x2a00 + index)), .service = 0,
                                                              .properties = CAP_BLE_PROPERTY_READ};
    cap_ble_mitm_mirror_t plan;
    ok(cap_ble_mitm_plan(services, 1, characteristics, CAP_BLE_MITM_CHARACTERISTICS_MAX + 1, &plan) ==
           CAP_BLE_ERR_TOO_LONG,
       "a table past the characteristic bound is refused, not truncated");
}

static void refuses_null_arguments(void)
{
    cap_ble_mitm_mirror_t plan;
    cap_ble_service_t service = {0};
    cap_ble_characteristic_t characteristic = {0};
    ok(cap_ble_mitm_plan(NULL, 0, &characteristic, 1, &plan) == CAP_BLE_ERR_ARGUMENT &&
           cap_ble_mitm_plan(&service, 1, NULL, 0, &plan) == CAP_BLE_ERR_ARGUMENT &&
           cap_ble_mitm_plan(&service, 1, &characteristic, 1, NULL) == CAP_BLE_ERR_ARGUMENT,
       "a missing table or output is refused, not read");
}

int main(void)
{
    mirrors_one_granted_services_characteristics();
    refuses_a_second_granted_service();
    refuses_past_the_characteristic_bound();
    refuses_null_arguments();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
