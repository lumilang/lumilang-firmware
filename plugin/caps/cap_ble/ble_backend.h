#pragma once
/* Where the radio is: the panel's is NimBLE (ble_backend_nimble.c); a host test supplies a mock (fake_cap_ble.c).
 * The backend calls back into cap_ble.c with cap_ble_backend_*, from whichever task the stack runs on. @req PLG-109 */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    /* 0, or CAP_BLE_ERR_NO_RADIO/STACK: a passive scan of `duration_ms`, begun now or once the stack is up. */
    int32_t (*start)(uint32_t duration_ms);
    void (*stop)(void);              /* cancels a scan, begun or pending; nothing when there is none */
    uint32_t (*now_ms)(void);
    void *(*allocate)(size_t bytes);   /* zeroed; PSRAM where the board has it */
    void (*lock)(void);              /* around the scan's table only; never held across start or stop */
    void (*unlock)(void);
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
