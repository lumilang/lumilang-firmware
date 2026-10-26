/* @req PLG-109 @req PLG-110
 *
 * The `ble` capability's double, which is the capability over a mock radio and a mock GATT server.
 *
 * @double-uses-real plugin/caps/cap_ble/cap_ble.c
 *
 * cap_ble.c touches no radio, so it is compiled unchanged; this is only ble_backend.h's leaf: a clock a test moves,
 * a stack that begins at once, later or never, what it hears, and one peripheral's attribute database.
 * Not seen: the controller's duplicate filter, its timing, the host task, ATT's own 30 s timeout.
 */
#include <stdlib.h>
#include <string.h>

#include "cap_ble.h"
#include "fakes.h"
#include "../../caps/cap_ble/ble_backend.h"

static uint32_t s_now;
static int32_t s_start_answer;
static bool s_begins_at_start = true;
static bool s_allocation_fails, s_ends_at_start;
static int s_starts, s_stops, s_lock_depth;
static uint32_t s_last_duration;
static bool s_last_active;
enum { QUEUED_MAX = 4 };
static struct {
    uint8_t address[6], address_type, event_type, data[CAP_BLE_ADVERT_MAX], length;
    int8_t rssi;
} s_queued[QUEUED_MAX];
static size_t s_queued_count;

/* --------------------------------------------------------------------------------- the GATT server -- */

enum { SERVICES_MAX = 20, CHARACTERISTICS_MAX = 40, VALUE_BYTES = 300 };

typedef struct {
    uint8_t uuid[16], length;
    uint16_t start_handle, end_handle;
} fake_service_t;

typedef struct {
    uint8_t uuid[16], length, properties;
    uint16_t value_handle, configuration;
    uint8_t value[VALUE_BYTES];
    size_t value_length;
    uint8_t subscription[2];
} fake_characteristic_t;

/* What a held step does once fake_ble_gatt_answer() lets it. */
typedef enum { HELD_NONE, HELD_SERVICES, HELD_CHARACTERISTICS, HELD_DESCRIPTORS, HELD_READ, HELD_WRITE } held_t;

static fake_service_t s_services[SERVICES_MAX];
static fake_characteristic_t s_characteristics[CHARACTERISTICS_MAX];
static size_t s_service_count, s_characteristic_count;
static int32_t s_connect_answer;
static int32_t s_security_answer;   /* start_security()'s own immediate answer; 0 begun */
static bool s_links_at_connect = true, s_link_up, s_attempting, s_gatt_held;
static uint16_t s_mtu = 23;
static uint8_t s_fail_att;
static int s_connects, s_disconnects;
static uint8_t s_target[6], s_target_type;
static struct {
    held_t step;
    uint16_t start_handle, end_handle;
    bool subscribing;   /* the held write is to a configuration descriptor, turning it on */
} s_held;
static struct {
    uint16_t handle;
    uint8_t data[8], length;
} s_after_subscribe[QUEUED_MAX];
static size_t s_after_subscribe_count;

void fake_ble_reset(void)
{
    s_start_answer = 0;
    s_begins_at_start = true;
    s_allocation_fails = s_ends_at_start = false;
    s_starts = s_stops = s_lock_depth = 0;
    s_last_duration = 0;
    s_last_active = false;
    s_queued_count = 0;   /* the clock and the real tables carry on, as on a panel */
    s_service_count = s_characteristic_count = 0;
    s_connect_answer = 0;
    s_links_at_connect = true;
    s_link_up = s_attempting = s_gatt_held = false;
    s_mtu = 23;
    s_fail_att = 0;
    s_connects = s_disconnects = 0;
    s_held.step = HELD_NONE;
    s_after_subscribe_count = 0;
    s_security_answer = 0;
}

void fake_ble_advance(uint32_t milliseconds) { s_now += milliseconds; }

void fake_ble_start_answers(int32_t code, bool begins)
{
    s_start_answer = code;
    s_begins_at_start = begins;
}

void fake_ble_allocation_fails(bool fails) { s_allocation_fails = fails; }

void fake_ble_ends_at_start(bool ends) { s_ends_at_start = ends; }

void fake_ble_hear(const uint8_t address[6], uint8_t address_type, uint8_t event_type, int8_t rssi,
                   const uint8_t *data, size_t length)
{
    cap_ble_report_t report = {.address_type = address_type, .event_type = event_type, .rssi = rssi, .data = data,
                               .length = (uint8_t) length};
    for (size_t byte = 0; byte < 6; byte++) report.address[byte] = address[5 - byte];   /* on air: LSB first */
    cap_ble_backend_report(&report);
}

void fake_ble_queue(const uint8_t address[6], uint8_t address_type, uint8_t event_type, int8_t rssi,
                    const uint8_t *data, size_t length)
{
    if (s_queued_count == QUEUED_MAX || length > CAP_BLE_ADVERT_MAX) return;
    memcpy(s_queued[s_queued_count].address, address, 6);
    memcpy(s_queued[s_queued_count].data, data, length);
    s_queued[s_queued_count].address_type = address_type;
    s_queued[s_queued_count].event_type = event_type;
    s_queued[s_queued_count].rssi = rssi;
    s_queued[s_queued_count++].length = (uint8_t) length;
}

void fake_ble_begin(void) { cap_ble_backend_began(); }

void fake_ble_end(int32_t stack_code) { cap_ble_backend_ended(stack_code); }

int fake_ble_starts(void) { return s_starts; }
int fake_ble_stops(void) { return s_stops; }
uint32_t fake_ble_last_duration(void) { return s_last_duration; }
bool fake_ble_last_active(void) { return s_last_active; }
int fake_ble_lock_depth(void) { return s_lock_depth; }

void fake_ble_gatt_service(const uint8_t *uuid, size_t length, uint16_t start_handle, uint16_t end_handle)
{
    if (s_service_count == SERVICES_MAX || length > 16) return;
    fake_service_t *service = &s_services[s_service_count++];
    memcpy(service->uuid, uuid, length);
    service->length = (uint8_t) length;
    service->start_handle = start_handle;
    service->end_handle = end_handle;
}

void fake_ble_gatt_characteristic(const uint8_t *uuid, size_t length, uint16_t value_handle, uint8_t properties,
                                  uint16_t configuration, const uint8_t *value, size_t value_length)
{
    if (s_characteristic_count == CHARACTERISTICS_MAX || length > 16 || value_length > VALUE_BYTES) return;
    fake_characteristic_t *characteristic = &s_characteristics[s_characteristic_count++];
    *characteristic = (fake_characteristic_t) {.length = (uint8_t) length, .properties = properties,
                                               .value_handle = value_handle, .configuration = configuration,
                                               .value_length = value_length};
    memcpy(characteristic->uuid, uuid, length);
    if (value_length) memcpy(characteristic->value, value, value_length);
}

void fake_ble_connect_answers(int32_t code, bool links)
{
    s_connect_answer = code;
    s_links_at_connect = links;
}

void fake_ble_link_up(int32_t stack_code, uint16_t mtu)
{
    s_attempting = false;
    s_link_up = stack_code == 0;
    cap_ble_backend_connected(stack_code, mtu);
}

void fake_ble_security_answers(int32_t code) { s_security_answer = code; }

/* As the stack's own BLE_GAP_EVENT_ENC_CHANGE would: 0 now paired and encrypted, else why not. */
void fake_ble_security_changed(int32_t status) { cap_ble_backend_security_changed(status); }

void fake_ble_link_down(int32_t hci_reason)
{
    s_link_up = false;
    s_held.step = HELD_NONE;
    cap_ble_backend_disconnected(hci_reason, 0);
}

void fake_ble_mtu(uint16_t mtu) { s_mtu = mtu; }

void fake_ble_gatt_hold(bool held) { s_gatt_held = held; }

void fake_ble_gatt_fails(uint8_t att_error) { s_fail_att = att_error; }

void fake_ble_notify(uint16_t handle, const uint8_t *data, size_t length, bool indication)
{
    cap_ble_backend_notification(handle, data, length, indication);
}

void fake_ble_notify_after_subscribe(uint16_t handle, const uint8_t *data, size_t length)
{
    if (s_after_subscribe_count == QUEUED_MAX || length > sizeof s_after_subscribe[0].data) return;
    s_after_subscribe[s_after_subscribe_count].handle = handle;
    memcpy(s_after_subscribe[s_after_subscribe_count].data, data, length);
    s_after_subscribe[s_after_subscribe_count++].length = (uint8_t) length;
}

int fake_ble_connects(void) { return s_connects; }
int fake_ble_disconnects(void) { return s_disconnects; }

const uint8_t *fake_ble_last_target(uint8_t *address_type)
{
    if (address_type) *address_type = s_target_type;
    return s_target;
}

static fake_characteristic_t *characteristic_with(uint16_t handle, bool *configuration)
{
    for (size_t index = 0; index < s_characteristic_count; index++) {
        fake_characteristic_t *characteristic = &s_characteristics[index];
        *configuration = characteristic->configuration && characteristic->configuration == handle;
        if (characteristic->value_handle == handle || *configuration) return characteristic;
    }
    return NULL;
}

int fake_ble_gatt_value(uint16_t handle, uint8_t *out, size_t room)
{
    bool configuration;
    fake_characteristic_t *characteristic = characteristic_with(handle, &configuration);
    if (!characteristic) return -1;
    const uint8_t *bytes = configuration ? characteristic->subscription : characteristic->value;
    size_t length = configuration ? 2 : characteristic->value_length;
    memcpy(out, bytes, length < room ? length : room);
    return (int) length;
}

/* -------------------------------------------------------------------------------- the server's steps -- */

/* A step taken now, or kept for fake_ble_gatt_answer() while held; 0 either way. */
static int32_t step(held_t kind, uint16_t start_handle, uint16_t end_handle);

static void answer_services(void)
{
    for (size_t index = 0; index < s_service_count; index++)
        cap_ble_backend_service(s_services[index].uuid, s_services[index].length, s_services[index].start_handle,
                                s_services[index].end_handle);
    cap_ble_backend_discovered(0);
}

static void answer_characteristics(uint16_t start_handle, uint16_t end_handle)
{
    for (size_t index = 0; index < s_characteristic_count; index++) {
        const fake_characteristic_t *characteristic = &s_characteristics[index];
        if (characteristic->value_handle > start_handle && characteristic->value_handle <= end_handle)
            cap_ble_backend_characteristic(characteristic->uuid, characteristic->length, characteristic->value_handle,
                                           characteristic->properties);
    }
    cap_ble_backend_discovered(0);
}

static void answer_descriptors(uint16_t start_handle, uint16_t end_handle)
{
    static const uint8_t CONFIGURATION[2] = {0x02, 0x29};
    for (size_t index = 0; index < s_characteristic_count; index++) {
        uint16_t handle = s_characteristics[index].configuration;
        if (handle >= start_handle && handle <= end_handle) cap_ble_backend_descriptor(CONFIGURATION, 2, handle);
    }
    cap_ble_backend_discovered(0);
}

/* A read in fragments of the MTU less one, as ATT's Read and Read Blob would answer it. */
static void answer_read(uint16_t handle)
{
    bool configuration;
    const fake_characteristic_t *characteristic = characteristic_with(handle, &configuration);
    size_t fragment = s_mtu - 1u, length = characteristic ? characteristic->value_length : 0;
    for (size_t offset = 0; characteristic && offset < length; offset += fragment)
        cap_ble_backend_value((uint16_t) offset, characteristic->value + offset, length - offset < fragment ? length - offset : fragment);
    cap_ble_backend_completed(characteristic ? 0 : 0x101, characteristic ? 0 : 0x01);
}

static void answer_held(void)
{
    held_t kind = s_held.step;
    s_held.step = HELD_NONE;
    if (s_fail_att && (kind == HELD_READ || kind == HELD_WRITE)) {
        cap_ble_backend_completed(0x100 + s_fail_att, s_fail_att);
        s_fail_att = 0;
        return;
    }
    switch (kind) {
    case HELD_SERVICES: answer_services(); break;
    case HELD_CHARACTERISTICS: answer_characteristics(s_held.start_handle, s_held.end_handle); break;
    case HELD_DESCRIPTORS: answer_descriptors(s_held.start_handle, s_held.end_handle); break;
    case HELD_READ: answer_read(s_held.start_handle); break;
    case HELD_WRITE:
        cap_ble_backend_completed(0, 0);
        for (size_t index = 0; s_held.subscribing && index < s_after_subscribe_count; index++)
            fake_ble_notify(s_after_subscribe[index].handle, s_after_subscribe[index].data, s_after_subscribe[index].length, false);
        if (s_held.subscribing) s_after_subscribe_count = 0;
        break;
    case HELD_NONE: break;
    }
}

void fake_ble_gatt_answer(void) { answer_held(); }

static int32_t step(held_t kind, uint16_t start_handle, uint16_t end_handle)
{
    if (!s_link_up) return 0x207;   /* NimBLE's ENOTCONN */
    s_held.step = kind;
    s_held.start_handle = start_handle;
    s_held.end_handle = end_handle;
    if (!s_gatt_held) answer_held();
    return 0;
}

/* ------------------------------------------------------------------------------------- the backend -- */

static int32_t start(uint32_t duration_ms, bool active)
{
    s_starts++;
    s_last_duration = duration_ms;
    s_last_active = active;
    if (s_start_answer < 0) return s_start_answer;
    if (!s_begins_at_start) return 0;
    cap_ble_backend_began();
    for (size_t index = 0; index < s_queued_count; index++) {
        fake_ble_hear(s_queued[index].address, s_queued[index].address_type, s_queued[index].event_type,
                      s_queued[index].rssi, s_queued[index].data, s_queued[index].length);
    }
    s_queued_count = 0;
    if (s_ends_at_start) cap_ble_backend_ended(0);
    return 0;
}

static void stop(void) { s_stops++; }

static uint32_t now_ms(void) { return s_now; }

static void *allocate(size_t bytes) { return s_allocation_fails ? NULL : calloc(1, bytes); }

static void lock(void) { s_lock_depth++; }

static void unlock(void) { s_lock_depth--; }

static int32_t open_link(const uint8_t address[6], uint8_t address_type, uint32_t timeout_ms)
{
    (void) timeout_ms;
    s_connects++;
    for (size_t byte = 0; byte < 6; byte++) s_target[byte] = address[5 - byte];
    s_target_type = address_type;
    if (s_connect_answer < 0) return s_connect_answer;
    s_attempting = true;
    if (s_links_at_connect) fake_ble_link_up(0, s_mtu);
    return 0;
}

/* As NimBLE: a cancelled attempt reports a failed connect, an ended link a local termination (HCI 0x16). */
static void close_link(void)
{
    s_disconnects++;
    s_held.step = HELD_NONE;
    if (s_attempting) {
        s_attempting = false;
        cap_ble_backend_connected(0x202, 0);
    } else if (s_link_up) {
        s_link_up = false;
        cap_ble_backend_disconnected(0x16, 0);
    }
}

static int32_t discover_services(void) { return step(HELD_SERVICES, 0, 0); }

static int32_t discover_characteristics(uint16_t start_handle, uint16_t end_handle)
{
    return step(HELD_CHARACTERISTICS, start_handle, end_handle);
}

static int32_t discover_descriptors(uint16_t start_handle, uint16_t end_handle)
{
    return step(HELD_DESCRIPTORS, start_handle, end_handle);
}

static int32_t read_value(uint16_t handle) { return step(HELD_READ, handle, handle); }

static int32_t write_value(uint16_t handle, const uint8_t *data, size_t length, bool response)
{
    bool configuration;
    fake_characteristic_t *characteristic = characteristic_with(handle, &configuration);
    if (!s_link_up) return 0x207;
    bool refused = response && s_fail_att;   /* a write the peer refuses leaves the value as it was */
    if (characteristic && configuration && length == 2 && !refused) memcpy(characteristic->subscription, data, 2);
    if (characteristic && !configuration && length <= VALUE_BYTES && !refused) {
        memcpy(characteristic->value, data, length);
        characteristic->value_length = length;
    }
    s_held.subscribing = configuration && length == 2 && data[0];
    return response ? step(HELD_WRITE, handle, handle) : 0;
}

static int32_t start_security(void) { return s_security_answer; }

const cap_ble_backend_t *cap_ble_platform(void)
{
    static const cap_ble_backend_t backend = {start, stop, now_ms, allocate, lock, unlock, open_link, close_link,
                                              discover_services, discover_characteristics, discover_descriptors,
                                              read_value, write_value, start_security};
    return &backend;
}
