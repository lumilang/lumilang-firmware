/* @req PLG-114
 *
 * cap_ble_mitm.c's one entry point, over the real cap_ble.c and the mock radio PLG-110's own tests run: an address
 * outside the compiled grant is refused before cap_ble_connect ever reaches the radio, and a plugin id with no
 * grant at all is refused the same way; the grant's own target still connects, exactly as a plain client's would.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ble_mitm test_cap_ble_mitm.c ../caps/cap_ble/cap_ble.c \
 *        ../caps/cap_ble/cap_ble_mitm.c ../host/fakes/fake_cap_ble.c -I../caps/cap_ble/include -I../host/fakes \
 *        -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_ble.h"
#include "cap_ble_mitm.h"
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
static const uint8_t UNLISTED[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

/* plugc's compiled table (plugin_set.c), as if a MITM relay plugin's manifest granted one real peripheral. */
const cap_ble_grant_entry_t ble_grants[] = {{"ble-mitm-relay", "a4:c1:38:01:02:03/180f"}};
const size_t ble_grant_count = sizeof ble_grants / sizeof ble_grants[0];

static void refuses_unlisted_address(void)
{
    fake_ble_reset();
    ok(cap_ble_mitm_connect("ble-mitm-relay", UNLISTED, 5000) == CAP_BLE_ERR_NOT_GRANTED && fake_ble_connects() == 0,
       "an address outside the compiled grant is refused before the radio is touched");
}

static void refuses_ungranted_plugin(void)
{
    fake_ble_reset();
    ok(cap_ble_mitm_connect("no-such-relay", GRANTED, 5000) == CAP_BLE_ERR_NOT_GRANTED && fake_ble_connects() == 0,
       "a plugin id with no compiled grant has nothing it may proxy");
}

static void connects_the_granted_address(void)
{
    fake_ble_reset();
    fake_ble_connect_answers(0, true);
    int32_t connection = cap_ble_mitm_connect("ble-mitm-relay", GRANTED, 5000);
    ok(connection > 0 && fake_ble_connects() == 1,
       "the grant's own address reaches cap_ble_connect, same as a plain client's");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void connects_the_grants_default_target(void)
{
    fake_ble_reset();
    fake_ble_connect_answers(0, true);
    int32_t connection = cap_ble_mitm_connect("ble-mitm-relay", NULL, 5000);
    ok(connection > 0 && fake_ble_connects() == 1,
       "NULL resolves the grant's own target, as cap_ble_connect does for a plain client");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void connect_paired_refuses_unlisted_address(void)
{
    fake_ble_reset();
    ok(cap_ble_mitm_connect_paired("ble-mitm-relay", UNLISTED, 5000) == CAP_BLE_ERR_NOT_GRANTED &&
           fake_ble_connects() == 0,
       "cap_ble_mitm_connect_paired refuses an unlisted address before the radio is touched too");
}

static void connect_paired_pairs_before_discovery(void)
{
    fake_ble_reset();
    fake_ble_connect_answers(0, true);
    int32_t connection = cap_ble_mitm_connect_paired("ble-mitm-relay", GRANTED, 5000);
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    ok(connection > 0 && status.state == CAP_BLE_LINK_PAIRING,
       "the grant's own address pairs before discovery, same gate as the plain connect");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

static void pairs_the_connection_it_already_owns(void)
{
    fake_ble_reset();
    fake_ble_connect_answers(0, true);
    int32_t connection = cap_ble_mitm_connect("ble-mitm-relay", GRANTED, 5000);
    ok(cap_ble_mitm_pair("someone-else", connection) == CAP_BLE_ERR_DENIED,
       "a plugin that did not open the connection may not pair it either");
    ok(cap_ble_mitm_pair("ble-mitm-relay", connection) == 0, "the connection's own owner may pair it");
    cap_ble_disconnect(connection, "ble-mitm-relay");
}

int main(void)
{
    refuses_unlisted_address();
    refuses_ungranted_plugin();
    connects_the_granted_address();
    connects_the_grants_default_target();
    connect_paired_refuses_unlisted_address();
    connect_paired_pairs_before_discovery();
    pairs_the_connection_it_already_owns();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
