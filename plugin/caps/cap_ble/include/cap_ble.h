#pragma once
/* Capability `ble`: a scan for nearby BLE advertisers, bounded in time, read back by cursor (PLG-109), and one
 * connection to a granted peripheral as a GATT client (PLG-110, below). A passive scan sends nothing; an active one
 * sends scan requests, which every device in range can see. One scan or one connection runs in the image at a time;
 * its tables stay readable until the next one.
 * Every call answers a count or a negative CAP_BLE_ERR_*; none asserts or blocks. Any task. @req PLG-109 @req PLG-110 */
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
    CAP_BLE_ERR_BUSY      = -3,   /* a scan or a connection is live, or an operation is pending */
    CAP_BLE_ERR_SCAN      = -4,   /* not the latest scan: never started, or a newer one replaced its table */
    CAP_BLE_ERR_DENIED    = -5,   /* another owner's scan */
    CAP_BLE_ERR_NO_MEMORY = -6,   /* no room for the device table */
    CAP_BLE_ERR_STACK     = -7,   /* the stack refused to begin discovery */
    CAP_BLE_ERR_SIZE      = -8,   /* the caller's room is too small */
    CAP_BLE_ERR_NOT_GRANTED   = -9,    /* the target is outside the grant, or there is no grant */
    CAP_BLE_ERR_NOT_FOUND     = -10,   /* a name pattern matches no device in the latest scan */
    CAP_BLE_ERR_AMBIGUOUS     = -11,   /* it matches more than one: name the address */
    CAP_BLE_ERR_CONNECTION    = -12,   /* not the latest connection, or it ended */
    CAP_BLE_ERR_HANDLE        = -13,   /* not the value handle of a listed characteristic */
    CAP_BLE_ERR_NOT_PERMITTED = -14,   /* the characteristic's properties forbid it, or it has no configuration descriptor */
    CAP_BLE_ERR_ATT           = -15,   /* the peer answered an ATT error: `att_error` */
    CAP_BLE_ERR_PAIRING       = -16,   /* the peer wants authentication or authorization, which needs pairing */
    CAP_BLE_ERR_ENCRYPTION    = -17,   /* the peer wants an encrypted link, which needs pairing */
    CAP_BLE_ERR_TIMEOUT       = -18,   /* no answer within CAP_BLE_OPERATION_MAX_MS; the link was dropped */
    CAP_BLE_ERR_TOO_LONG      = -19,   /* a write longer than the link's MTU less 3, or than CAP_BLE_VALUE_MAX */
    CAP_BLE_ERR_NOT_READY     = -20,   /* the connection is still connecting or discovering */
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

typedef enum {
    CAP_BLE_SCAN_PASSIVE = 0,   /* listens only */
    CAP_BLE_SCAN_ACTIVE,        /* sends a scan request to each advertiser that allows one, and keeps its response */
} cap_ble_scan_mode_t;

typedef struct {
    uint32_t duration_ms;       /* 1..CAP_BLE_SCAN_MAX_MS */
    int8_t min_rssi;            /* weaker reports are counted in reports_weak, not kept; -127 keeps every one */
    cap_ble_scan_mode_t mode;   /* a zeroed request is passive */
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
    cap_ble_scan_mode_t mode;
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
    uint8_t response[CAP_BLE_ADVERT_MAX];   /* the latest scan response, exactly as received; active scans only */
    uint8_t response_length;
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

/* Begins a scan in the request's mode for `owner`: the scan id (> 0), or ARGUMENT, BUSY, NO_RADIO, NO_MEMORY, STACK.
 * The table of the previous scan is cleared. The stack may begin it a little later (STARTING); it ends by its duration
 * at most. */
int32_t cap_ble_scan_start(const cap_ble_scan_request_t *request, const char *owner);

/* Ends `scan` now (0), or SCAN, DENIED (another owner's). Ending an ended scan answers 0. */
int32_t cap_ble_scan_stop(int32_t scan, const char *owner);

/* The latest scan's state and counters; 0, or ARGUMENT. Answers for a scan id of 0 too (state IDLE). */
int32_t cap_ble_scan_status(cap_ble_scan_status_t *out);

/* Devices that changed after `since` (0 for all), oldest change first, at most `room`; their count, or SCAN,
 * ARGUMENT. `*next` is the cursor to pass next time: the last one written, or the head when none were. */
int32_t cap_ble_scan_read(int32_t scan, uint32_t since, cap_ble_device_t *out, size_t room, uint32_t *next);

/* Every scan `owner` runs, stopped, and its connection ended: a stopped plugin, module or script. How many (0..2). */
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

/* "passive", "active"; and back: the mode a name gives, or ARGUMENT for any other text or NULL. */
const char *cap_ble_scan_mode_name(cap_ble_scan_mode_t mode);
int32_t cap_ble_scan_mode_parse(const char *name);

/* "busy", "no-radio", ... for a code; "ok" for >= 0. */
const char *cap_ble_error_name(int32_t code);
/* ------------------------------------------------------------------------- the central role (PLG-110) -- */
/* One connection to one peripheral, under a grant: it discovers the GATT database on connect, then reads, writes and
 * subscribes one operation at a time; notifications land in a ring read by cursor. Nothing pairs. @req PLG-110 */

#define CAP_BLE_GRANT_SERVICES_MAX      4u
#define CAP_BLE_PATTERN_BYTES          30u      /* a name pattern and its NUL: the longest advertised name */
#define CAP_BLE_GRANT_TEXT_MAX        192u      /* "<target>/<uuid>,..": a pattern and four 36-character UUIDs */
#define CAP_BLE_CONNECT_DEFAULT_MS   5000u
#define CAP_BLE_CONNECT_MAX_MS      10000u
#define CAP_BLE_OPERATION_MAX_MS    10000u      /* an operation, or discovery, unanswered this long drops the link */
#define CAP_BLE_GATT_SERVICES_MAX      16u      /* primary services kept; more are counted */
#define CAP_BLE_CHARACTERISTICS_MAX    32u      /* of the granted services; more are counted */
#define CAP_BLE_VALUE_MAX             128u      /* bytes of a value kept; a longer one says its length and `truncated` */
#define CAP_BLE_NOTIFICATIONS_MAX      16u      /* the ring; unread ones overwritten are counted */
#define CAP_BLE_LINK_JSON_MAX         512u      /* each of the connection JSON writers never needs more */

/* A characteristic's properties, as the peer declares them (Core Specification Vol 3 Part G 3.3.1.1). */
enum {
    CAP_BLE_PROPERTY_BROADCAST = 0x01, CAP_BLE_PROPERTY_READ = 0x02, CAP_BLE_PROPERTY_WRITE_NO_RESPONSE = 0x04,
    CAP_BLE_PROPERTY_WRITE = 0x08, CAP_BLE_PROPERTY_NOTIFY = 0x10, CAP_BLE_PROPERTY_INDICATE = 0x20,
    CAP_BLE_PROPERTY_SIGNED_WRITE = 0x40, CAP_BLE_PROPERTY_EXTENDED = 0x80,
};

/* What a subscription asks for: the value written to the client characteristic configuration descriptor. */
typedef enum { CAP_BLE_SUBSCRIBE_OFF = 0, CAP_BLE_SUBSCRIBE_NOTIFY = 1, CAP_BLE_SUBSCRIBE_INDICATE = 2 } cap_ble_subscribe_t;

typedef struct {
    uint8_t bytes[16];   /* little-endian, as on air */
    uint8_t length;      /* 2, 4 or 16 */
} cap_ble_uuid_t;

/* What a connection may reach: one target and the services under it. Text form "<target>/<uuid>,<uuid>..", the
 * target an address ("a4:c1:38:01:02:03") or a name pattern ("ATC_*", `*` any run) matched against the latest scan. */
typedef struct {
    char owner[CAP_BLE_OWNER_BYTES];
    bool by_address;
    uint8_t address[6];                           /* most significant byte first, as printed */
    char name_pattern[CAP_BLE_PATTERN_BYTES];
    uint8_t service_count;                        /* 1..CAP_BLE_GRANT_SERVICES_MAX */
    cap_ble_uuid_t services[CAP_BLE_GRANT_SERVICES_MAX];
} cap_ble_grant_t;

typedef enum {
    CAP_BLE_LINK_IDLE = 0,      /* no connection since boot */
    CAP_BLE_LINK_CONNECTING,
    CAP_BLE_LINK_PAIRING,       /* connected; cap_ble_connect_paired() is pairing before discovery begins */
    CAP_BLE_LINK_DISCOVERING,   /* connected; services, characteristics and descriptors are being read */
    CAP_BLE_LINK_READY,
    CAP_BLE_LINK_ENDED,         /* `end` says why; the discovered tables stay readable */
} cap_ble_link_state_t;

typedef enum {
    CAP_BLE_LINK_END_NONE = 0,
    CAP_BLE_LINK_END_REQUESTED,          /* cap_ble_disconnect(), or its owner stopped */
    CAP_BLE_LINK_END_CONNECT_TIMEOUT,    /* not established within the connect's timeout */
    CAP_BLE_LINK_END_CONNECT_FAILED,     /* the stack could not establish it; `stack_code` */
    CAP_BLE_LINK_END_PEER,               /* the peripheral closed it */
    CAP_BLE_LINK_END_LINK_LOST,          /* supervision timeout: out of range, or powered off */
    CAP_BLE_LINK_END_PAIRING,            /* the peripheral closed it for authentication: it wants pairing */
    CAP_BLE_LINK_END_TIMEOUT,            /* an operation or discovery had no answer within 10 s; the link was dropped */
    CAP_BLE_LINK_END_DISCOVERY_FAILED,   /* the GATT database could not be read; `stack_code` */
    CAP_BLE_LINK_END_STACK,              /* any other reason; `stack_code` */
} cap_ble_link_end_t;

typedef enum { CAP_BLE_OPERATION_READ = 1, CAP_BLE_OPERATION_WRITE, CAP_BLE_OPERATION_SUBSCRIBE } cap_ble_operation_kind_t;

typedef enum { CAP_BLE_OPERATION_PENDING = 1, CAP_BLE_OPERATION_DONE, CAP_BLE_OPERATION_FAILED } cap_ble_operation_state_t;

typedef struct {
    int32_t connection;              /* the id cap_ble_connect() answered; 0 before the first */
    cap_ble_link_state_t state;
    cap_ble_link_end_t end;
    int32_t stack_code;              /* the HCI disconnect reason, or the stack's code, for the ends that keep one */
    uint8_t address[6];              /* most significant byte first */
    uint8_t address_type;            /* CAP_BLE_ADDRESS_* */
    uint16_t mtu;                    /* the link's ATT MTU: a write carries at most mtu - 3 bytes */
    uint32_t elapsed_ms;             /* since the connect was asked for */
    uint32_t services;               /* listed */
    uint32_t services_unlisted;      /* over CAP_BLE_GATT_SERVICES_MAX */
    uint32_t characteristics;        /* listed, of the granted services */
    uint32_t characteristics_unlisted;
    uint32_t notifications;          /* received, every one */
    uint32_t notifications_dropped;  /* overwritten in the ring before anyone read them */
    uint32_t notifications_unknown;  /* from a handle no listed characteristic has */
    uint32_t head;                   /* the newest notification's sequence */
    int32_t operation;               /* the latest operation's id; 0 none */
    cap_ble_operation_state_t operation_state;
    bool encrypted;                  /* cap_ble_security_start() finished pairing; false for a plain client */
    int32_t security_error;          /* 0, or why the latest cap_ble_security_start() failed */
} cap_ble_link_status_t;

typedef struct {
    cap_ble_uuid_t uuid;
    uint16_t start_handle, end_handle;
    bool granted;                    /* its characteristics were discovered and may be reached */
} cap_ble_service_t;

typedef struct {
    cap_ble_uuid_t uuid;
    uint8_t service;                 /* its index in the service list */
    uint8_t properties;              /* CAP_BLE_PROPERTY_* */
    uint16_t value_handle;           /* what every operation names */
    uint16_t end_handle;
    uint16_t configuration_handle;   /* its client characteristic configuration descriptor; 0: none found */
    cap_ble_subscribe_t subscribed;
} cap_ble_characteristic_t;

typedef struct {
    int32_t operation;
    cap_ble_operation_kind_t kind;
    cap_ble_operation_state_t state;
    int32_t error;                   /* 0, or why it failed: a CAP_BLE_ERR_* */
    uint8_t att_error;               /* the peer's ATT error code, for ATT, PAIRING and ENCRYPTION; else 0 */
    uint16_t handle;
    uint32_t elapsed_ms;
    uint16_t length;                 /* a read's whole length, even past CAP_BLE_VALUE_MAX */
    bool truncated;
    uint8_t value[CAP_BLE_VALUE_MAX];
} cap_ble_operation_t;

typedef struct {
    uint32_t sequence;
    uint16_t handle;
    bool indication;
    uint32_t at_ms;                  /* since the connect was asked for */
    uint16_t length;
    bool truncated;
    uint8_t value[CAP_BLE_VALUE_MAX];
} cap_ble_notification_t;

/* One row of plugc's table (plugin_set.c): a plugin id and its manifest's `hardware.ble` in text form. */
typedef struct {
    const char *owner;
    const char *text;
} cap_ble_grant_entry_t;

/* `text` ("<target>/<uuid>,..") as a grant for `owner`; 0, or ARGUMENT (the form, an empty service list, more than
 * CAP_BLE_GRANT_SERVICES_MAX). */
int32_t cap_ble_grant_parse(const char *text, const char *owner, cap_ble_grant_t *out);

/* The grant plugc compiled into this image from `plugin_id`'s manifest (`hardware.ble`); 0, or NOT_GRANTED. */
int32_t cap_ble_grant_for(const char *plugin_id, cap_ble_grant_t *out);

/* Connects to the grant's target, as `grant->owner`: the connection id (> 0), or ARGUMENT, NOT_GRANTED, NOT_FOUND,
 * AMBIGUOUS, BUSY (a scan or a connection is live), NO_RADIO, NO_MEMORY, STACK. `address` (most significant byte
 * first) picks one device a name pattern allows; NULL connects to the target itself. The address type is the latest
 * scan's for that address, else public. `timeout_ms` 1..CAP_BLE_CONNECT_MAX_MS; discovery follows on its own. */
int32_t cap_ble_connect(const cap_ble_grant_t *grant, const uint8_t *address, uint32_t timeout_ms);

/* Like cap_ble_connect, but pairs (cap_ble_security_start's own Just Works policy) before discovery begins
 * instead of after it succeeds - for a peripheral that refuses discovery itself without pairing first. Same
 * answers as cap_ble_connect; a peer that refuses or cannot complete the pairing ends the link
 * CAP_BLE_LINK_END_PAIRING before any discovery is attempted, named, never silently skipped. */
int32_t cap_ble_connect_paired(const cap_ble_grant_t *grant, const uint8_t *address, uint32_t timeout_ms);

/* Ends `connection` (0), or CONNECTION, DENIED. Ending an ended one answers 0. */
int32_t cap_ble_disconnect(int32_t connection, const char *owner);

/* Starts pairing on `connection`'s own link, requires it READY, Just Works only (no input or output capability).
 * 0 begun, or CONNECTION, DENIED, NOT_READY, STACK. The result lands in cap_ble_link_status()'s
 * `encrypted`/`security_error`; a peer whose own capability still insists on a passkey or numeric comparison
 * ends the link instead of silently completing. A plain client (PLG-110) never calls this. */
int32_t cap_ble_security_start(int32_t connection, const char *owner);

/* The latest connection's state and counters; 0, or ARGUMENT. */
int32_t cap_ble_link_status(cap_ble_link_status_t *out);

/* The listed services from `from`, at most `room`; their count, or CONNECTION, NOT_READY. */
int32_t cap_ble_services_read(int32_t connection, size_t from, cap_ble_service_t *out, size_t room);

/* The listed characteristics from `from`, at most `room`; their count, or CONNECTION, NOT_READY. */
int32_t cap_ble_characteristics_read(int32_t connection, size_t from, cap_ble_characteristic_t *out, size_t room);

/* Operations, one at a time per connection, each answering its id (> 0) or CONNECTION, NOT_READY, DENIED, BUSY
 * (one is pending), HANDLE (not a listed characteristic's value handle), NOT_PERMITTED (its properties forbid it),
 * TOO_LONG, STACK. The result is cap_ble_operation_result()'s; a write without response is done at once. */
int32_t cap_ble_value_read(int32_t connection, uint16_t handle, const char *owner);
int32_t cap_ble_value_write(int32_t connection, uint16_t handle, const uint8_t *data, size_t length, bool response,
                            const char *owner);
int32_t cap_ble_subscribe(int32_t connection, uint16_t handle, cap_ble_subscribe_t mode, const char *owner);

/* The latest operation of `connection`, when it is `operation`; 0, or CONNECTION, ARGUMENT (not the latest). */
int32_t cap_ble_operation_result(int32_t connection, int32_t operation, cap_ble_operation_t *out);

/* Notifications after `since` (0 for all kept), oldest first, at most `room`; their count, or CONNECTION, ARGUMENT
 * (past the head). `*next` is the cursor to pass next; `*skipped` how many after `since` were overwritten unread. */
int32_t cap_ble_notifications_read(int32_t connection, uint32_t since, cap_ble_notification_t *out, size_t room,
                                   uint32_t *next, uint32_t *skipped);

/* The Bluetooth SIG name of a characteristic UUID ("Battery Level"), or NULL; as cap_ble_service_name(). */
const char *cap_ble_characteristic_name(const uint8_t *uuid, size_t length);

/* The JSON shapes the BLECONN lines and the MCP tools answer (calling-capabilities.md); their length, or SIZE.
 * CAP_BLE_LINK_JSON_MAX always fits each. A service's name and a characteristic's service come from `services`. */
int32_t cap_ble_link_json(const cap_ble_link_status_t *status, char *out, size_t room);
int32_t cap_ble_service_json(const cap_ble_service_t *service, char *out, size_t room);
int32_t cap_ble_characteristic_json(const cap_ble_characteristic_t *characteristic, const cap_ble_service_t *service,
                                    char *out, size_t room);
int32_t cap_ble_operation_json(const cap_ble_operation_t *operation, char *out, size_t room);
int32_t cap_ble_notification_json(const cap_ble_notification_t *notification, char *out, size_t room);

/* "idle", "connecting", "discovering", "ready", "ended"; "requested", "connect-timeout", ... "" for none;
 * "read", "write", "subscribe"; "pending", "done", "failed"; "off", "notify", "indicate". */
const char *cap_ble_link_state_name(cap_ble_link_state_t state);
const char *cap_ble_link_end_name(cap_ble_link_end_t end);
const char *cap_ble_operation_kind_name(cap_ble_operation_kind_t kind);
const char *cap_ble_operation_state_name(cap_ble_operation_state_t state);
const char *cap_ble_subscribe_name(cap_ble_subscribe_t mode);

