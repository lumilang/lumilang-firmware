#pragma once
/* Where the radio is: the panel's is NimBLE (ble_backend_nimble.c); a host test supplies a mock (fake_cap_ble.c).
 * The backend calls back into cap_ble.c with cap_ble_backend_*, from whichever task the stack runs on; cap_ble.c
 * calls the backend outside its lock, and may do so from inside a callback. @req PLG-109 @req PLG-110 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    /* 0, or CAP_BLE_ERR_NO_RADIO/STACK: a scan of `duration_ms`, begun now or once the stack is up; `active` sends
     * scan requests. */
    int32_t (*start)(uint32_t duration_ms, bool active);
    void (*stop)(void);              /* cancels a scan, begun or pending; nothing when there is none */
    uint32_t (*now_ms)(void);
    void *(*allocate)(size_t bytes);   /* zeroed; PSRAM where the board has it */
    void (*lock)(void);              /* around the tables only; never held across a call into the stack */
    void (*unlock)(void);
    /* 0, or NO_RADIO/STACK: connect to `address` (least significant byte first), now or once the stack is up. */
    int32_t (*open_link)(const uint8_t address[6], uint8_t address_type, uint32_t timeout_ms);
    void (*close_link)(void);          /* cancels a connect, or ends the link; nothing when there is none */
    /* Each 0 begun, or the stack's code: its results come back through the callbacks below. */
    int32_t (*discover_services)(void);
    int32_t (*discover_characteristics)(uint16_t start_handle, uint16_t end_handle);
    int32_t (*discover_descriptors)(uint16_t start_handle, uint16_t end_handle);
    int32_t (*read_value)(uint16_t handle);   /* the whole value, in fragments */
    int32_t (*write_value)(uint16_t handle, const uint8_t *data, size_t length, bool response);
    int32_t (*start_security)(void);   /* begins pairing on the current link; 0 begun, or the stack's own code */
} cap_ble_backend_t;

const cap_ble_backend_t *cap_ble_platform(void);

/* One advertisement report, as the controller gave it. */
typedef struct {
    uint8_t address[6];   /* least significant byte first, as on air */
    uint8_t address_type;
    uint8_t event_type;   /* 0 ADV_IND, 1 ADV_DIRECT_IND, 2 ADV_SCAN_IND, 3 ADV_NONCONN_IND, 4 SCAN_RSP */
    int8_t rssi;
    const uint8_t *data;
    uint8_t length;
} cap_ble_report_t;

void cap_ble_backend_began(void);                      /* the stack is scanning */
void cap_ble_backend_report(const cap_ble_report_t *report);
void cap_ble_backend_ended(int32_t stack_code);        /* the stack ended the scan; 0 at its duration */

/* The connect's outcome: 0 and the link's MTU, CAP_BLE_ERR_TIMEOUT when the stack's own timeout ran out, else its code. */
void cap_ble_backend_connected(int32_t stack_code, uint16_t mtu);
/* The link ended: `hci_reason` the HCI disconnect reason (0..255), or -1 with the stack's own `stack_code`. */
void cap_ble_backend_disconnected(int32_t hci_reason, int32_t stack_code);
void cap_ble_backend_mtu(uint16_t mtu);
/* Discovery results, one call each, then cap_ble_backend_discovered(): 0 when the procedure completed. */
void cap_ble_backend_service(const uint8_t *uuid, size_t length, uint16_t start_handle, uint16_t end_handle);
void cap_ble_backend_characteristic(const uint8_t *uuid, size_t length, uint16_t value_handle, uint8_t properties);
void cap_ble_backend_descriptor(const uint8_t *uuid, size_t length, uint16_t handle);
void cap_ble_backend_discovered(int32_t stack_code);
/* A read's fragment at `offset`; then cap_ble_backend_completed() ends the read or a write: 0, or the stack's code
 * with the peer's ATT error (0 when it was not one). */
void cap_ble_backend_value(uint16_t offset, const uint8_t *data, size_t length);
void cap_ble_backend_completed(int32_t stack_code, uint8_t att_error);
void cap_ble_backend_notification(uint16_t handle, const uint8_t *data, size_t length, bool indication);
/* The link's encryption state changed after a start_security() call: 0 now paired and encrypted, else the
 * stack's own code for why not (never reached for a plain client, which never calls start_security). */
void cap_ble_backend_security_changed(int32_t status);
