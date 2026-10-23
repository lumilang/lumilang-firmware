#pragma once
/* Capability `ble`: a passive scan for nearby BLE advertisers, bounded in time, read back by cursor. It sends nothing:
 * no scan request, no connection. One scan runs in the image at a time; its table stays readable until the next one.
 * Every call answers a count or a negative CAP_BLE_ERR_*; none asserts or blocks. Any task. @req PLG-109 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_BLE_SCAN_MAX_MS     30000u   /* a scan's duration is 1..this: it always ends on its own */
#define CAP_BLE_START_MAX_MS     3000u   /* the stack must begin a requested scan within this, or it ends `no-start` */
#define CAP_BLE_DEVICES_MAX        32u   /* addresses one scan keeps; reports from more are counted, not kept */
#define CAP_BLE_ADVERT_MAX         31u   /* a legacy advertisement's bytes */
#define CAP_BLE_NAME_MAX           29u   /* the longest name a legacy advertisement can carry */
#define CAP_BLE_SERVICES_MAX       14u   /* 16-bit UUIDs that fit in one advertisement */
#define CAP_BLE_SERVICE_DATA_MAX    4u
#define CAP_BLE_UNRESOLVED_MAX     15u   /* AD structures in 31 bytes, at two bytes each at least */
#define CAP_BLE_OWNER_BYTES        32u   /* a plugin id and its NUL */
#define CAP_BLE_DEVICE_JSON_MAX  1536u   /* cap_ble_device_json() never needs more */
#define CAP_BLE_STATUS_JSON_MAX   384u   /* nor cap_ble_status_json() */

enum {
    CAP_BLE_ERR_ARGUMENT  = -1,   /* NULL, a duration outside 1..CAP_BLE_SCAN_MAX_MS, a cursor past the scan's head */
    CAP_BLE_ERR_NO_RADIO  = -2,   /* the BLE stack would not start: no controller, or no memory for it */
    CAP_BLE_ERR_BUSY      = -3,   /* a scan is starting or running; it ends by its duration or by stop */
    CAP_BLE_ERR_SCAN      = -4,   /* not the latest scan: never started, or a newer one replaced its table */
    CAP_BLE_ERR_DENIED    = -5,   /* another owner's scan */
    CAP_BLE_ERR_NO_MEMORY = -6,   /* no room for the device table */
    CAP_BLE_ERR_STACK     = -7,   /* the stack refused to begin discovery */
    CAP_BLE_ERR_SIZE      = -8,   /* the caller's room is too small */
};

typedef enum {
    CAP_BLE_STATE_IDLE = 0,   /* no scan since boot */
    CAP_BLE_STATE_STARTING,   /* asked for; the stack has not begun it yet (it is syncing with its controller) */
    CAP_BLE_STATE_RUNNING,
    CAP_BLE_STATE_ENDED,      /* `end` says why; the table stays readable */
} cap_ble_state_t;

typedef enum {
    CAP_BLE_END_NONE = 0,     /* not ended */
    CAP_BLE_END_DURATION,     /* ran its full duration */
    CAP_BLE_END_STOPPED,      /* cap_ble_scan_stop(), or its owner stopped */
    CAP_BLE_END_STACK,        /* the stack ended it early; `stack_code` is its reason */
    CAP_BLE_END_NO_START,     /* the stack did not begin within CAP_BLE_START_MAX_MS */
    CAP_BLE_END_OVERRUN,      /* the stack did not end it at its duration; it was cancelled a second later */
} cap_ble_end_t;

typedef struct {
    uint32_t duration_ms;   /* 1..CAP_BLE_SCAN_MAX_MS */
    int8_t min_rssi;        /* weaker reports are counted in reports_weak, not kept; -127 keeps every one */
} cap_ble_scan_request_t;

typedef struct {
    int32_t scan;               /* the id cap_ble_scan_start() answered; 0 before the first */
    cap_ble_state_t state;
    cap_ble_end_t end;
    int32_t stack_code;         /* the stack's own reason for CAP_BLE_END_STACK, else 0 */
    uint32_t duration_ms;
    uint32_t elapsed_ms;        /* since the stack began it; 0 while starting */
    uint32_t remaining_ms;      /* 0 once ended */
    int8_t min_rssi;
    uint32_t devices;           /* addresses in the table */
    uint32_t reports;           /* advertisements received, every one */
    uint32_t reports_dropped;   /* from new addresses once the table was full, or over CAP_BLE_ADVERT_MAX */
    uint32_t reports_weak;      /* under min_rssi */
    uint32_t head;              /* the newest change's sequence number: a cursor at head has read everything */
} cap_ble_scan_status_t;

/* An address's type as the air gives it; a random one's kind is in its top two bits (cap_ble_address_kind). */
enum { CAP_BLE_ADDRESS_PUBLIC = 0, CAP_BLE_ADDRESS_RANDOM = 1 };

/* One advertiser, as the scan last heard it. */
typedef struct {
    uint8_t address[6];          /* most significant byte first, as printed */
    uint8_t address_type;        /* CAP_BLE_ADDRESS_* */
    bool connectable;            /* its advertisement invites a connection (ADV_IND, ADV_DIRECT_IND) */
    int8_t rssi;                 /* dBm, of the latest report; 127 when the controller gave none */
    uint32_t sequence;           /* its last change: first heard, new advertisement bytes, or a name learned */
    uint32_t reports;
    uint32_t first_seen_ms;      /* since the scan began */
    uint32_t last_seen_ms;
    uint8_t name[CAP_BLE_NAME_MAX];   /* the last name any of its advertisements carried; bytes, not checked */
    uint8_t name_length;              /* 0: none heard */
    bool name_complete;               /* the complete name (AD 0x09), not a shortened one (0x08) */
    uint8_t advert[CAP_BLE_ADVERT_MAX];   /* the latest advertisement, exactly as received */
    uint8_t advert_length;
} cap_ble_device_t;

/* Bytes `at`..`at + length` of the advertisement a parse was made from: nothing is copied. */
typedef struct {
    uint8_t at;
    uint8_t length;
} cap_ble_span_t;

/* What one advertisement says, resolved where the Core Specification Supplement defines it; every other AD
 * structure's type is in `unresolved`, and its bytes are still in the advertisement. */
typedef struct {
    cap_ble_span_t name;          /* length 0: none */
    bool name_complete;
    cap_ble_span_t services[CAP_BLE_SERVICES_MAX];   /* each a little-endian UUID of 2, 4 or 16 bytes */
    uint8_t service_count;
    bool services_complete;       /* every list it carried said "complete" (AD 0x03, 0x05, 0x07) */
    cap_ble_span_t service_data_uuid[CAP_BLE_SERVICE_DATA_MAX];   /* AD 0x16, 0x20, 0x21 */
    cap_ble_span_t service_data[CAP_BLE_SERVICE_DATA_MAX];
    uint8_t service_data_count;
    bool has_manufacturer;        /* AD 0xFF */
    uint16_t company;             /* Bluetooth SIG company identifier */
    cap_ble_span_t manufacturer_data;
    bool has_tx_power;
    int8_t tx_power;              /* dBm */
    bool has_appearance;
    uint16_t appearance;
    bool has_flags;
    uint8_t flags;
    uint8_t unresolved[CAP_BLE_UNRESOLVED_MAX];   /* AD types not read above, in order, or past a list's room */
    uint8_t unresolved_count;
    bool malformed;               /* a length ran past the end: what follows it is in the bytes only */
} cap_ble_advert_t;

/* Begins a passive scan for `owner`: the scan id (> 0), or ARGUMENT, BUSY, NO_RADIO, NO_MEMORY, STACK. The table of
 * the previous scan is cleared. The stack may begin it a little later (STARTING); it ends by its duration at most. */
int32_t cap_ble_scan_start(const cap_ble_scan_request_t *request, const char *owner);

/* Ends `scan` now (0), or SCAN, DENIED (another owner's). Ending an ended scan answers 0. */
int32_t cap_ble_scan_stop(int32_t scan, const char *owner);

/* The latest scan's state and counters; 0, or ARGUMENT. Answers for a scan id of 0 too (state IDLE). */
int32_t cap_ble_scan_status(cap_ble_scan_status_t *out);

/* Devices that changed after `since` (0 for all), oldest change first, at most `room`; their count, or SCAN,
 * ARGUMENT. `*next` is the cursor to pass next time: the last one written, or the head when none were. */
int32_t cap_ble_scan_read(int32_t scan, uint32_t since, cap_ble_device_t *out, size_t room, uint32_t *next);

/* Every scan `owner` runs, stopped: a stopped plugin, module or script. How many (0 or 1). */
size_t cap_ble_release_owner(const char *owner);

/* Parses `length` bytes of AD structures; 0, or ARGUMENT. A malformed tail is flagged, never read past. */
int32_t cap_ble_advert_parse(const uint8_t *advert, size_t length, cap_ble_advert_t *out);

/* "1234", "12345678" or "0000fe95-0000-1000-8000-00805f9b34fb" from a UUID's little-endian bytes (2, 4 or 16);
 * its length, or ARGUMENT, SIZE (room 37 always fits). */
int32_t cap_ble_uuid_text(const uint8_t *uuid, size_t length, char *out, size_t room);

/* The Bluetooth SIG name of a service UUID ("Battery"), or NULL when this table does not know it. A 128-bit UUID on
 * the Bluetooth base is named as its 16-bit short form. */
const char *cap_ble_service_name(const uint8_t *uuid, size_t length);

/* "public", "random-static", "random-resolvable", "random-non-resolvable" (random addresses rotate). */
const char *cap_ble_address_kind(const cap_ble_device_t *device);

/* One device as a JSON object, the shape lumilang.ble and the BLE verbs answer (calling-capabilities.md); its length,
 * or SIZE. CAP_BLE_DEVICE_JSON_MAX always fits. */
int32_t cap_ble_device_json(const cap_ble_device_t *device, char *out, size_t room);

/* The status as a JSON object, the shape lumilang.ble.status() and BLESCAN answer; its length, or SIZE. */
int32_t cap_ble_status_json(const cap_ble_scan_status_t *status, char *out, size_t room);

/* "idle", "starting", "running", "ended"; "duration", "stopped", "stack", "no-start", "overrun", "" for none. */
const char *cap_ble_state_name(cap_ble_state_t state);
const char *cap_ble_end_name(cap_ble_end_t end);

/* "busy", "no-radio", ... for a code; "ok" for >= 0. */
const char *cap_ble_error_name(int32_t code);
