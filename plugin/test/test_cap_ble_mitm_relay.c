/* @req PLG-111 @req PLG-112
 *
 * The relay's integration layer over the real cap_ble.c and its mock GATT server (fake_cap_ble.c): a real
 * discovery feeds cap_ble_mitm_plan_from_connection, a phone's write reaches the real peripheral's own value
 * handle, a real notification updates the cache the phone would read, and a link that ends for pairing before
 * it is ready never reaches a plan (PLG-112's refusal path).
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ble_mitm_relay test_cap_ble_mitm_relay.c ../caps/cap_ble/cap_ble.c \
 *        ../caps/cap_ble/cap_ble_mitm.c ../caps/cap_ble/cap_ble_mitm_mirror.c ../caps/cap_ble/cap_ble_mitm_relay.c \
 *        ../host/fakes/fake_cap_ble.c -I../caps/cap_ble/include -I../host/fakes -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_ble.h"
#include "cap_ble_mitm.h"
#include "cap_ble_mitm_mirror.h"
#include "cap_ble_mitm_relay.h"
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static const uint8_t GRANTED[6] = {0xa4, 0xc1, 0x38, 0x01, 0x02, 0x03};
static const uint8_t SERVICE_UUID[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                         0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
static const uint8_t CHARACTERISTIC_UUID[16] = {0xf0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                                0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
enum { VALUE_HANDLE = 0x0003, CONFIGURATION_HANDLE = 0x0004 };

const cap_ble_grant_entry_t ble_grants[] = {
    {"ble-mitm-relay", "a4:c1:38:01:02:03/ffeeddcc-bbaa-9988-7766-554433221100"}};
const size_t ble_grant_count = sizeof ble_grants / sizeof ble_grants[0];

/* Connects, discovers over the mock GATT server (one service, one read/write/notify characteristic) and answers
 * the connection id; the link is READY by the time this returns (fake_ble_gatt_hold defaults off). */
static int32_t connected_and_discovered(void)
{
    fake_ble_reset();
    fake_ble_gatt_service(SERVICE_UUID, 16, 0x0001, 0x0005);
    fake_ble_gatt_characteristic(CHARACTERISTIC_UUID, 16, VALUE_HANDLE,
                                 CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_WRITE | CAP_BLE_PROPERTY_NOTIFY,
                                 CONFIGURATION_HANDLE, (const uint8_t[]) {0x2a}, 1);
    fake_ble_connect_answers(0, true);
    return cap_ble_mitm_connect("ble-mitm-relay", GRANTED, 5000);
}

static void real_discovery_feeds_the_plan(void)
{
    int32_t connection = connected_and_discovered();
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    cap_ble_mitm_mirror_t plan;
    int32_t planned = cap_ble_mitm_plan_from_connection(connection, &plan);
    ok(connection > 0 && status.state == CAP_BLE_LINK_READY && planned == 0 && plan.characteristic_count == 1 &&
           plan.characteristics[0].real_value_handle == VALUE_HANDLE &&
           plan.characteristics[0].uuid.bytes[0] == 0xf0,
       "a real discovered table, not a fabricated one, plans the mirror");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void write_forwards_to_the_real_peripheral(void)
{
    int32_t connection = connected_and_discovered();
    cap_ble_mitm_mirror_t plan;
    cap_ble_mitm_plan_from_connection(connection, &plan);
    cap_ble_mitm_relay_t relay;
    int32_t started = cap_ble_mitm_relay_start(connection, &plan, &relay);
    uint8_t written[2] = {0x11, 0x22};
    int32_t operation = cap_ble_mitm_relay_write(&relay, 0, written, sizeof written, true, "ble-mitm-relay");
    uint8_t peripheral_value[2] = {0};
    int reached = fake_ble_gatt_value(VALUE_HANDLE, peripheral_value, sizeof peripheral_value);
    uint8_t cached[2] = {0};
    int32_t cached_length = cap_ble_mitm_relay_cached_value(&relay, 0, cached, sizeof cached);
    ok(started == 0 && operation > 0 && reached == 2 && !memcmp(peripheral_value, written, 2) &&
           cached_length == 2 && !memcmp(cached, written, 2),
       "the phone's write reaches the real peripheral's own value handle and is cached");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void a_write_the_real_device_refuses_is_not_cached(void)
{
    int32_t connection = connected_and_discovered();
    cap_ble_mitm_mirror_t plan;
    cap_ble_mitm_plan_from_connection(connection, &plan);
    cap_ble_mitm_relay_t relay;
    cap_ble_mitm_relay_start(connection, &plan, &relay);
    fake_ble_gatt_hold(true);   /* the first write stays pending, so the second is refused CAP_BLE_ERR_BUSY */
    cap_ble_mitm_relay_write(&relay, 0, (const uint8_t[]) {0xaa}, 1, true, "ble-mitm-relay");
    int32_t refused = cap_ble_mitm_relay_write(&relay, 0, (const uint8_t[]) {0xbb}, 1, true, "ble-mitm-relay");
    uint8_t cached[1] = {0};
    int32_t cached_length = cap_ble_mitm_relay_cached_value(&relay, 0, cached, sizeof cached);
    ok(refused < 0 && cached_length == 1 && cached[0] == 0xaa,
       "a write the real device refuses outright is never cached, even though the phone already sent it");
    fake_ble_gatt_hold(false);
    fake_ble_gatt_answer();
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void a_real_notification_updates_the_cache(void)
{
    int32_t connection = connected_and_discovered();
    cap_ble_mitm_mirror_t plan;
    cap_ble_mitm_plan_from_connection(connection, &plan);
    cap_ble_mitm_relay_t relay;
    cap_ble_mitm_relay_start(connection, &plan, &relay);
    uint8_t notified[3] = {0x01, 0x02, 0x03};   // namecheck: ok past tense of notify, missing from the wordlist
    fake_ble_notify(VALUE_HANDLE, notified, sizeof notified, false);
    uint8_t indices[4] = {0xff, 0xff, 0xff, 0xff};   // namecheck: ok plural of index, missing from the wordlist
    int32_t updated = cap_ble_mitm_relay_poll(&relay, indices, sizeof indices);
    uint8_t cached[3] = {0};
    int32_t cached_length = cap_ble_mitm_relay_cached_value(&relay, 0, cached, sizeof cached);
    ok(updated == 1 && indices[0] == 0 && cached_length == 3 && !memcmp(cached, notified, 3),
       "the real peripheral's notification updates the cache the phone would read, by mirror index");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void a_link_that_ends_for_pairing_never_reaches_a_plan(void)
{
    fake_ble_reset();
    fake_ble_gatt_hold(true);   /* holds discovery open so the link ends while still CONNECTING/DISCOVERING */
    fake_ble_connect_answers(0, true);
    int32_t connection = cap_ble_mitm_connect("ble-mitm-relay", GRANTED, 5000);
    fake_ble_link_down(0x05);   /* the peripheral's own authentication failure (HCI 0x05) */
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    cap_ble_mitm_mirror_t plan;
    int32_t planned = cap_ble_mitm_plan_from_connection(connection, &plan);
    ok(status.end == CAP_BLE_LINK_END_PAIRING && planned == CAP_BLE_ERR_NOT_READY,
       "a link the peripheral ends for pairing never reaches READY, so the relay refuses rather than mirrors or "
       "forwards anything for it (PLG-112)");
    fake_ble_gatt_hold(false);
}

int main(void)
{
    real_discovery_feeds_the_plan();
    write_forwards_to_the_real_peripheral();
    a_write_the_real_device_refuses_is_not_cached();
    a_real_notification_updates_the_cache();
    a_link_that_ends_for_pairing_never_reaches_a_plan();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
