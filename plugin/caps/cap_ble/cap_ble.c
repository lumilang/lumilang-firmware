/* The `ble` capability's logic, platform-free: the scan's lifetime and deadlines, the device table, the cursor, and
 * what an advertisement says (PLG-109); the connection, its grant, discovery, operations and notification ring
 * (PLG-110). ble_backend_nimble.c is the radio. @req PLG-109 @req PLG-110 */
#include "cap_ble.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ble_backend.h"

#define OVERRUN_GRACE_MS 1000u   /* past its duration, a scan the stack has not ended is cancelled */
#define RSSI_UNKNOWN 127
#define SCAN_RESPONSE 4u   /* a report's event_type when it answers an active scan's request */

enum {
    AD_FLAGS = 0x01, AD_UUID16_SOME = 0x02, AD_UUID16_ALL = 0x03, AD_UUID32_SOME = 0x04, AD_UUID32_ALL = 0x05,
    AD_UUID128_SOME = 0x06, AD_UUID128_ALL = 0x07, AD_NAME_SHORT = 0x08, AD_NAME_COMPLETE = 0x09, AD_TX_POWER = 0x0A,
    AD_SERVICE_DATA16 = 0x16, AD_APPEARANCE = 0x19, AD_SERVICE_DATA32 = 0x20, AD_SERVICE_DATA128 = 0x21,
    AD_MANUFACTURER = 0xFF,
};

static struct {
    int32_t scan;
    cap_ble_state_t state;
    cap_ble_end_t end;
    int32_t stack_code;
    char owner[CAP_BLE_OWNER_BYTES];
    uint32_t duration_ms, requested_ms, began_ms, ended_ms;
    int8_t min_rssi;
    cap_ble_scan_mode_t mode;
    bool discovering;   /* the stack began it: elapsed counts from began_ms */
    uint32_t reports, reports_dropped, reports_weak, head;
    size_t device_count;
} s_scan;

static cap_ble_device_t *s_devices;   /* CAP_BLE_DEVICES_MAX, allocated by the first scan and kept */
static bool s_allocating;             /* a first start is allocating the table: a second is BUSY meanwhile */

static void table_lock(void)
{
    if (cap_ble_platform()->lock) cap_ble_platform()->lock();
}

static void table_unlock(void)
{
    if (cap_ble_platform()->unlock) cap_ble_platform()->unlock();
}

static bool live(void) { return s_scan.state == CAP_BLE_STATE_STARTING || s_scan.state == CAP_BLE_STATE_RUNNING; }

static void finish(cap_ble_end_t end, int32_t stack_code, uint32_t now)
{
    s_scan.state = CAP_BLE_STATE_ENDED;
    s_scan.end = end;
    s_scan.stack_code = stack_code;
    s_scan.ended_ms = now;
}

/* The deadlines the stack can miss, applied under the lock; true when the stack must be told to cancel. */
static bool settle(uint32_t now)
{
    if (s_scan.state == CAP_BLE_STATE_STARTING && now - s_scan.requested_ms >= CAP_BLE_START_MAX_MS) {
        finish(CAP_BLE_END_NO_START, 0, now);
        return true;
    }
    if (s_scan.state == CAP_BLE_STATE_RUNNING && now - s_scan.began_ms >= s_scan.duration_ms + OVERRUN_GRACE_MS) {
        finish(CAP_BLE_END_OVERRUN, 0, now);
        return true;
    }
    return false;
}

static bool link_settle(uint32_t now);
static bool link_busy(uint32_t now);

/* settle() and link_settle(), and the cancels they ask for, outside the lock as the backend requires. */
static void settle_now(void)
{
    table_lock();
    uint32_t now = cap_ble_platform()->now_ms();
    bool cancel = settle(now), drop = link_settle(now);
    table_unlock();
    if (cancel) cap_ble_platform()->stop();
    if (drop) cap_ble_platform()->close_link();
}

static bool owner_valid(const char *owner)
{
    return owner && owner[0] && memchr(owner, '\0', CAP_BLE_OWNER_BYTES);
}

/* The table allocated by the first start, outside the lock; returns with the lock held, 0 or why not. */
static int32_t claim_table(void)
{
    table_lock();
    bool allocate = !s_devices && !s_allocating && !live();
    s_allocating |= allocate;
    table_unlock();
    cap_ble_device_t *table = allocate ? cap_ble_platform()->allocate(CAP_BLE_DEVICES_MAX * sizeof *table) : NULL;
    table_lock();
    if (allocate) {
        s_devices = table;
        s_allocating = false;
    }
    bool busy = live() || s_allocating || link_busy(cap_ble_platform()->now_ms());
    if (!busy && s_devices) return 0;
    return busy ? CAP_BLE_ERR_BUSY : CAP_BLE_ERR_NO_MEMORY;
}

int32_t cap_ble_scan_start(const cap_ble_scan_request_t *request, const char *owner)
{
    const cap_ble_backend_t *backend = cap_ble_platform();
    if (!request || !owner_valid(owner) || request->duration_ms == 0 || request->duration_ms > CAP_BLE_SCAN_MAX_MS ||
        (unsigned) request->mode > CAP_BLE_SCAN_ACTIVE)
        return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    int32_t refused = claim_table();
    if (refused) {
        table_unlock();
        return refused;
    }
    int32_t scan = s_scan.scan == INT32_MAX ? 1 : s_scan.scan + 1;
    memset(&s_scan, 0, sizeof s_scan);
    memset(s_devices, 0, CAP_BLE_DEVICES_MAX * sizeof *s_devices);
    s_scan.scan = scan;
    s_scan.state = CAP_BLE_STATE_STARTING;
    snprintf(s_scan.owner, sizeof s_scan.owner, "%s", owner);
    s_scan.duration_ms = request->duration_ms;
    s_scan.min_rssi = request->min_rssi;
    s_scan.mode = request->mode;
    s_scan.requested_ms = backend->now_ms();
    table_unlock();

    int32_t started = backend->start(request->duration_ms, request->mode == CAP_BLE_SCAN_ACTIVE);
    if (started < 0) {
        table_lock();
        if (s_scan.scan == scan && live()) finish(CAP_BLE_END_NO_START, started, backend->now_ms());
        table_unlock();
        return started;
    }
    return scan;
}

int32_t cap_ble_scan_stop(int32_t scan, const char *owner)
{
    if (!owner_valid(owner)) return CAP_BLE_ERR_ARGUMENT;
    table_lock();
    int32_t result = scan <= 0 || scan != s_scan.scan                          ? CAP_BLE_ERR_SCAN
                   : strncmp(owner, s_scan.owner, CAP_BLE_OWNER_BYTES) != 0 ? CAP_BLE_ERR_DENIED : 0;
    bool cancel = result == 0 && live();
    if (cancel) finish(CAP_BLE_END_STOPPED, 0, cap_ble_platform()->now_ms());
    table_unlock();
    if (cancel) cap_ble_platform()->stop();
    return result;
}

static size_t link_release(const char *owner);

size_t cap_ble_release_owner(const char *owner)
{
    if (!owner_valid(owner)) return 0;
    table_lock();
    bool cancel = live() && !strncmp(owner, s_scan.owner, CAP_BLE_OWNER_BYTES);
    if (cancel) finish(CAP_BLE_END_STOPPED, 0, cap_ble_platform()->now_ms());
    table_unlock();
    if (cancel) cap_ble_platform()->stop();
    return cancel + link_release(owner);
}

int32_t cap_ble_scan_status(cap_ble_scan_status_t *out)
{
    if (!out) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    uint32_t now = cap_ble_platform()->now_ms();
    uint32_t until = s_scan.state == CAP_BLE_STATE_ENDED ? s_scan.ended_ms : now;
    uint32_t elapsed = s_scan.discovering ? until - s_scan.began_ms : 0;
    *out = (cap_ble_scan_status_t) {
        .scan = s_scan.scan, .state = s_scan.state, .end = s_scan.end, .stack_code = s_scan.stack_code,
        .duration_ms = s_scan.duration_ms, .elapsed_ms = elapsed, .min_rssi = s_scan.min_rssi,
        .mode = s_scan.mode,
        .remaining_ms = !live() ? 0 : elapsed < s_scan.duration_ms ? s_scan.duration_ms - elapsed : 0,
        .devices = (uint32_t) s_scan.device_count, .reports = s_scan.reports,
        .reports_dropped = s_scan.reports_dropped, .reports_weak = s_scan.reports_weak, .head = s_scan.head,
    };
    table_unlock();
    return 0;
}

/* @cost O(room * CAP_BLE_DEVICES_MAX): the next change after the cursor, found by a pass per device written */
int32_t cap_ble_scan_read(int32_t scan, uint32_t since, cap_ble_device_t *out, size_t room, uint32_t *next)
{
    if (!next || (room && !out)) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    int32_t count = scan <= 0 || scan != s_scan.scan ? CAP_BLE_ERR_SCAN : since > s_scan.head ? CAP_BLE_ERR_ARGUMENT : 0;
    uint32_t cursor = since;
    while (count >= 0 && (size_t) count < room) {
        const cap_ble_device_t *oldest = NULL;
        for (size_t index = 0; index < s_scan.device_count; index++) {
            const cap_ble_device_t *device = &s_devices[index];
            if (device->sequence > cursor && (!oldest || device->sequence < oldest->sequence)) oldest = device;
        }
        if (!oldest) break;
        out[count++] = *oldest;
        cursor = oldest->sequence;
    }
    table_unlock();
    if (count >= 0) *next = cursor;
    return count;
}

/* ---------------------------------------------------------------------------------------------- the backend's -- */

/* STARTING becomes RUNNING, the clock started; under the lock. */
static void begin(uint32_t now)
{
    if (s_scan.state != CAP_BLE_STATE_STARTING) return;
    s_scan.state = CAP_BLE_STATE_RUNNING;
    s_scan.began_ms = now;
    s_scan.discovering = true;
}

void cap_ble_backend_began(void)
{
    table_lock();
    begin(cap_ble_platform()->now_ms());
    table_unlock();
}

void cap_ble_backend_ended(int32_t stack_code)
{
    table_lock();
    if (live()) finish(stack_code == 0 ? CAP_BLE_END_DURATION : CAP_BLE_END_STACK, stack_code,
                       cap_ble_platform()->now_ms());
    table_unlock();
}

/* The name AD structure in an advertisement, if any; `complete` says which kind. */
static cap_ble_span_t find_name(const uint8_t *data, size_t length, bool *complete)
{
    cap_ble_span_t found = {0};
    for (size_t at = 0; at + 1 < length && data[at] && at + 1 + data[at] <= length; at += 1u + data[at]) {
        uint8_t type = data[at + 1];
        if ((type == AD_NAME_COMPLETE || (type == AD_NAME_SHORT && !*complete)) && data[at] > 1) {
            found = (cap_ble_span_t) {(uint8_t) (at + 2), (uint8_t) (data[at] - 1)};
            *complete = type == AD_NAME_COMPLETE;
        }
    }
    return found;
}

/* The length of the UTF-8 sequence at `text`, or 0 where it is not one (an overlong form, a surrogate, a cut). */
static size_t utf8_length(uint8_t lead)
{
    return lead < 0x80 ? 1 : lead < 0xC2 ? 0 : lead <= 0xDF ? 2 : lead <= 0xEF ? 3 : lead <= 0xF4 ? 4 : 0;
}

static size_t utf8_sequence(const uint8_t *text, size_t remaining)
{
    uint8_t lead = text[0];
    size_t length = utf8_length(lead);
    if (length > remaining) return 0;
    if (length <= 1) return length;
    for (size_t index = 1; index < length; index++) {
        if ((text[index] & 0xC0) != 0x80) return 0;
    }
    /* the second byte's range where the lead alone allows an overlong form, a surrogate or past U+10FFFF */
    uint8_t low = lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80, high = lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
    return text[1] >= low && text[1] <= high ? length : 0;
}

/* A name as the device keeps it: a byte that is not UTF-8 becomes '?' (the advertisement keeps the original). */
static void store_name(cap_ble_device_t *device, const uint8_t *name, size_t length)
{
    for (size_t at = 0; at < length;) {
        size_t sequence = utf8_sequence(name + at, length - at);
        if (!sequence) {
            device->name[at++] = '?';
            continue;
        }
        memcpy(device->name + at, name + at, sequence);
        at += sequence;
    }
    device->name_length = (uint8_t) length;
}

static cap_ble_device_t *find_device(const cap_ble_report_t *report)
{
    for (size_t index = 0; index < s_scan.device_count; index++) {
        cap_ble_device_t *device = &s_devices[index];
        bool same = device->address_type == (report->address_type & 1u);
        for (size_t byte = 0; same && byte < 6; byte++) same = device->address[byte] == report->address[5 - byte];
        if (same) return device;
    }
    return NULL;
}

/* `length` bytes into `kept`; true when they differ from what it held. */
static bool keep_bytes(uint8_t kept[CAP_BLE_ADVERT_MAX], uint8_t *kept_length, const uint8_t *data, uint8_t length)
{
    if (*kept_length == length && !memcmp(kept, data, length)) return false;
    memcpy(kept, data, length);
    *kept_length = length;
    return true;
}

/* A kept device updated from `report`; true when it changed (new advertisement or response bytes, or a new name). */
static bool update_device(cap_ble_device_t *device, const cap_ble_report_t *report, cap_ble_span_t name,
                          bool complete, uint32_t seen_ms)
{
    bool changed = false;
    device->rssi = report->rssi;
    device->reports++;
    device->last_seen_ms = seen_ms;
    if (report->event_type <= 3) device->connectable = report->event_type <= 1;
    if (report->event_type == SCAN_RESPONSE)
        changed = keep_bytes(device->response, &device->response_length, report->data, report->length);
    else
        changed = keep_bytes(device->advert, &device->advert_length, report->data, report->length);
    if (name.length && (device->name_length != name.length || device->name_complete != complete ||
                        memcmp(device->name, report->data + name.at, name.length))) {
        store_name(device, report->data + name.at, name.length);
        device->name_complete = complete;
        changed = true;
    }
    return changed;
}

static cap_ble_device_t *add_device(const cap_ble_report_t *report, uint32_t seen_ms)
{
    cap_ble_device_t *device = &s_devices[s_scan.device_count++];
    device->address_type = report->address_type & 1u;
    for (size_t byte = 0; byte < 6; byte++) device->address[byte] = report->address[5 - byte];
    device->first_seen_ms = seen_ms;
    return device;
}

/* @cost O(CAP_BLE_DEVICES_MAX) per report: the address looked up in the table */
void cap_ble_backend_report(const cap_ble_report_t *report)
{
    if (!report || (report->length && !report->data)) return;
    size_t length = report->length;
    bool complete = false;
    cap_ble_span_t name = find_name(report->data, length, &complete);
    if (name.length > CAP_BLE_NAME_MAX) name.length = CAP_BLE_NAME_MAX;
    uint32_t now = cap_ble_platform()->now_ms();
    table_lock();
    begin(now);
    if (s_scan.state != CAP_BLE_STATE_RUNNING || !s_devices) {
        table_unlock();
        return;
    }
    s_scan.reports++;
    cap_ble_device_t *device = find_device(report);
    if (report->rssi != RSSI_UNKNOWN && report->rssi < s_scan.min_rssi) {
        s_scan.reports_weak++;
    } else if ((!device && s_scan.device_count == CAP_BLE_DEVICES_MAX) || length > CAP_BLE_ADVERT_MAX) {
        s_scan.reports_dropped++;
    } else {
        bool added = !device;
        if (added) device = add_device(report, now - s_scan.began_ms);
        if (update_device(device, report, name, complete, now - s_scan.began_ms) || added)
            device->sequence = ++s_scan.head;
    }
    table_unlock();
}

/* --------------------------------------------------------------------------------------- the advertisement -- */

static void unresolved(cap_ble_advert_t *out, uint8_t type)
{
    if (out->unresolved_count < CAP_BLE_UNRESOLVED_MAX) out->unresolved[out->unresolved_count++] = type;
}

/* A list of `size`-byte UUIDs; false (unresolved) when its length is not a multiple or the room ran out. */
static bool read_services(cap_ble_advert_t *out, uint8_t at, uint8_t length, uint8_t size)
{
    if (length % size) return false;
    for (uint8_t offset = 0; offset < length; offset += size) {
        if (out->service_count == CAP_BLE_SERVICES_MAX) return false;
        out->services[out->service_count++] = (cap_ble_span_t) {(uint8_t) (at + offset), size};
    }
    return true;
}

static bool read_service_data(cap_ble_advert_t *out, uint8_t at, uint8_t length, uint8_t size)
{
    if (length < size || out->service_data_count == CAP_BLE_SERVICE_DATA_MAX) return false;
    out->service_data_uuid[out->service_data_count] = (cap_ble_span_t) {at, size};
    out->service_data[out->service_data_count++] = (cap_ble_span_t) {(uint8_t) (at + size), (uint8_t) (length - size)};
    return true;
}

/* A UUID list, service data or a name read into `out`; false when `type` is none of them or will not read. */
static bool read_listing(cap_ble_advert_t *out, uint8_t type, uint8_t at, uint8_t length, bool *all_complete)
{
    if (type >= AD_UUID16_SOME && type <= AD_UUID128_ALL) {
        *all_complete &= type & 1u;
        return read_services(out, at, length, type <= AD_UUID16_ALL ? 2 : type <= AD_UUID32_ALL ? 4 : 16);
    }
    switch (type) {
    case AD_SERVICE_DATA16: return read_service_data(out, at, length, 2);
    case AD_SERVICE_DATA32: return read_service_data(out, at, length, 4);
    case AD_SERVICE_DATA128: return read_service_data(out, at, length, 16);
    case AD_NAME_SHORT: case AD_NAME_COMPLETE:
        if (out->name_complete && type == AD_NAME_SHORT) return true;   /* a complete name was given too */
        out->name = (cap_ble_span_t) {at, length};
        out->name_complete = type == AD_NAME_COMPLETE;
        return true;
    default: return false;
    }
}

/* One AD structure's body read into `out`; false when this parser does not interpret it. */
static bool read_structure(cap_ble_advert_t *out, const uint8_t *advert, uint8_t type, uint8_t at, uint8_t length,
                           bool *all_complete)
{
    switch (type) {
    case AD_FLAGS:
        if (length != 1) return false;
        out->has_flags = true;
        out->flags = advert[at];
        return true;
    case AD_TX_POWER:
        if (length != 1) return false;
        out->has_tx_power = true;
        out->tx_power = (int8_t) advert[at];
        return true;
    case AD_APPEARANCE:
        if (length != 2) return false;
        out->has_appearance = true;
        out->appearance = (uint16_t) (advert[at] | advert[at + 1] << 8);
        return true;
    case AD_MANUFACTURER:
        if (length < 2 || out->has_manufacturer) return false;
        out->has_manufacturer = true;
        out->company = (uint16_t) (advert[at] | advert[at + 1] << 8);
        out->manufacturer_data = (cap_ble_span_t) {(uint8_t) (at + 2), (uint8_t) (length - 2)};
        return true;
    default: return read_listing(out, type, at, length, all_complete);
    }
}

int32_t cap_ble_advert_parse(const uint8_t *advert, size_t length, cap_ble_advert_t *out)
{
    if (!out || (length && !advert) || length > UINT8_MAX) return CAP_BLE_ERR_ARGUMENT;
    *out = (cap_ble_advert_t) {0};
    bool any_list = false, all_complete = true;
    for (size_t at = 0; at < length && advert[at];) {   /* a zero length ends the significant part */
        uint8_t field = advert[at];
        if (at + 1 + field > length) {
            out->malformed = true;
            break;
        }
        uint8_t type = advert[at + 1];
        any_list |= type >= AD_UUID16_SOME && type <= AD_UUID128_ALL;
        if (!read_structure(out, advert, type, (uint8_t) (at + 2), (uint8_t) (field - 1), &all_complete))
            unresolved(out, type);
        at += 1u + field;
    }
    out->services_complete = any_list && all_complete;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ names -- */

int32_t cap_ble_uuid_text(const uint8_t *uuid, size_t length, char *out, size_t room)
{
    if (!uuid || !out || (length != 2 && length != 4 && length != 16)) return CAP_BLE_ERR_ARGUMENT;
    if (room < length * 2 + (length == 16 ? 5 : 1)) return CAP_BLE_ERR_SIZE;
    size_t written = 0;
    for (size_t index = 0; index < length; index++) {   /* the bytes arrive least significant first */
        if (length == 16 && (index == 4 || index == 6 || index == 8 || index == 10)) out[written++] = '-';
        written += (size_t) snprintf(out + written, room - written, "%02x", uuid[length - 1 - index]);
    }
    return (int32_t) written;
}

typedef struct {
    uint16_t uuid;
    const char *name;
} uuid_name_t;

/* Bluetooth SIG Assigned Numbers, 16-bit UUIDs: the GATT Service list, and a few Member Service UUIDs a home is
 * full of. */
static const uuid_name_t SERVICE_NAMES[] = {
    {0x1800, "GAP"}, {0x1801, "GATT"}, {0x1802, "Immediate Alert"}, {0x1803, "Link Loss"}, {0x1804, "Tx Power"},
    {0x1805, "Current Time"}, {0x1806, "Reference Time Update"}, {0x1807, "Next DST Change"}, {0x1808, "Glucose"},
    {0x1809, "Health Thermometer"}, {0x180A, "Device Information"}, {0x180D, "Heart Rate"},
    {0x180E, "Phone Alert Status"}, {0x180F, "Battery"}, {0x1810, "Blood Pressure"}, {0x1811, "Alert Notification"},
    {0x1812, "Human Interface Device"}, {0x1813, "Scan Parameters"}, {0x1814, "Running Speed and Cadence"},
    {0x1815, "Automation IO"}, {0x1816, "Cycling Speed and Cadence"}, {0x1818, "Cycling Power"},
    {0x1819, "Location and Navigation"}, {0x181A, "Environmental Sensing"}, {0x181B, "Body Composition"},
    {0x181C, "User Data"}, {0x181D, "Weight Scale"}, {0x181E, "Bond Management"},
    {0x181F, "Continuous Glucose Monitoring"}, {0x1820, "Internet Protocol Support"}, {0x1821, "Indoor Positioning"},
    {0x1822, "Pulse Oximeter"}, {0x1823, "HTTP Proxy"}, {0x1824, "Transport Discovery"}, {0x1825, "Object Transfer"},
    {0x1826, "Fitness Machine"}, {0x1827, "Mesh Provisioning"}, {0x1828, "Mesh Proxy"},
    {0x1829, "Reconnection Configuration"}, {0x183A, "Insulin Delivery"}, {0x183B, "Binary Sensor"},
    {0x183C, "Emergency Configuration"}, {0x183E, "Physical Activity Monitor"}, {0x1843, "Audio Input Control"},
    {0x1844, "Volume Control"}, {0x1845, "Volume Offset Control"}, {0x1846, "Coordinated Set Identification"},
    {0x1848, "Media Control"}, {0x1849, "Generic Media Control"}, {0x184E, "Audio Stream Control"},
    {0x184F, "Broadcast Audio Scan"}, {0x1850, "Published Audio Capabilities"}, {0x1851, "Basic Audio Announcement"},
    {0x1852, "Broadcast Audio Announcement"}, {0x1853, "Common Audio"}, {0x1854, "Hearing Access"},
    {0x1855, "Telephony and Media Audio"}, {0x1856, "Public Broadcast Announcement"},
    {0xFCD2, "BTHome"}, {0xFD6F, "Exposure Notification"}, {0xFE2C, "Fast Pair (Google)"}, {0xFE95, "Xiaomi"},
    {0xFEAA, "Eddystone (Google)"},
};

/* The Bluetooth base UUID 00000000-0000-1000-8000-00805f9b34fb, least significant byte first, short form zeroed. */
static const uint8_t BASE_UUID[16] = {0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00};

/* Bluetooth SIG Assigned Numbers, 16-bit UUIDs: the GATT Characteristic list (0x2Axx, 0x2Bxx), the ones a home's
 * sensors, wearables and input devices carry. */
static const uuid_name_t CHARACTERISTIC_NAMES[] = {
    {0x2A00, "Device Name"}, {0x2A01, "Appearance"}, {0x2A04, "Peripheral Preferred Connection Parameters"},
    {0x2A05, "Service Changed"}, {0x2A06, "Alert Level"}, {0x2A07, "Tx Power Level"},
    {0x2A0F, "Local Time Information"}, {0x2A18, "Glucose Measurement"}, {0x2A19, "Battery Level"},
    {0x2A1C, "Temperature Measurement"}, {0x2A1D, "Temperature Type"}, {0x2A1E, "Intermediate Temperature"},
    {0x2A22, "Boot Keyboard Input Report"}, {0x2A23, "System ID"}, {0x2A24, "Model Number String"},
    {0x2A25, "Serial Number String"}, {0x2A26, "Firmware Revision String"}, {0x2A27, "Hardware Revision String"},
    {0x2A28, "Software Revision String"}, {0x2A29, "Manufacturer Name String"}, {0x2A2B, "Current Time"},
    {0x2A32, "Boot Keyboard Output Report"}, {0x2A33, "Boot Mouse Input Report"},
    {0x2A35, "Blood Pressure Measurement"}, {0x2A37, "Heart Rate Measurement"}, {0x2A38, "Body Sensor Location"},
    {0x2A39, "Heart Rate Control Point"}, {0x2A3F, "Alert Status"}, {0x2A4A, "HID Information"},
    {0x2A4B, "Report Map"}, {0x2A4C, "HID Control Point"}, {0x2A4D, "Report"}, {0x2A4E, "Protocol Mode"},
    {0x2A50, "PnP ID"}, {0x2A53, "RSC Measurement"}, {0x2A54, "RSC Feature"}, {0x2A5B, "CSC Measurement"},
    {0x2A5C, "CSC Feature"}, {0x2A5D, "Sensor Location"}, {0x2A63, "Cycling Power Measurement"},
    {0x2A6C, "Elevation"}, {0x2A6D, "Pressure"}, {0x2A6E, "Temperature"}, {0x2A6F, "Humidity"},
    {0x2A73, "Barometric Pressure Trend"}, {0x2A76, "UV Index"}, {0x2A7B, "Dew Point"},
    {0x2A9D, "Weight Measurement"}, {0x2A9E, "Weight Scale Feature"}, {0x2AA6, "Central Address Resolution"},
    {0x2ACC, "Fitness Machine Feature"}, {0x2AD2, "Indoor Bike Data"}, {0x2B29, "Client Supported Features"},
    {0x2B2A, "Database Hash"},
};

/* The 16-bit short form of a UUID on the Bluetooth base; false when it has none. */
static bool short_uuid(const uint8_t *uuid, size_t length, uint16_t *value)
{
    bool short_form = length == 2 || (length == 4 && !uuid[2] && !uuid[3]) ||
                      (length == 16 && !memcmp(uuid, BASE_UUID, 12) && !uuid[14] && !uuid[15]);
    const uint8_t *low = length == 16 ? uuid + 12 : uuid;
    if (short_form) *value = (uint16_t) (low[0] | low[1] << 8);
    return short_form;
}

/* @cost O(table) per lookup; the tables are 63 and 54 entries */
static const char *uuid_name(const uuid_name_t *table, size_t count, const uint8_t *uuid, size_t length)
{
    uint16_t value;
    if (!uuid || !short_uuid(uuid, length, &value)) return NULL;
    for (size_t index = 0; index < count; index++) {
        if (table[index].uuid == value) return table[index].name;
    }
    return NULL;
}

const char *cap_ble_service_name(const uint8_t *uuid, size_t length)
{
    return uuid_name(SERVICE_NAMES, sizeof SERVICE_NAMES / sizeof SERVICE_NAMES[0], uuid, length);
}

const char *cap_ble_characteristic_name(const uint8_t *uuid, size_t length)
{
    return uuid_name(CHARACTERISTIC_NAMES, sizeof CHARACTERISTIC_NAMES / sizeof CHARACTERISTIC_NAMES[0], uuid, length);
}

/* A random address's kind is in the top two bits of its most significant byte. */
static const char *kind_of(uint8_t address_type, const uint8_t address[6])
{
    static const char *const RANDOM_KINDS[] = {"random-non-resolvable", "random-resolvable", "random-reserved",
                                               "random-static"};
    return address_type == CAP_BLE_ADDRESS_PUBLIC ? "public" : RANDOM_KINDS[address[0] >> 6];
}

const char *cap_ble_address_kind(const cap_ble_device_t *device)
{
    return device ? kind_of(device->address_type, device->address) : "";
}

const char *cap_ble_state_name(cap_ble_state_t state)
{
    static const char *const names[] = {"idle", "starting", "running", "ended"};
    return (size_t) state < sizeof names / sizeof names[0] ? names[state] : "unknown";
}

const char *cap_ble_end_name(cap_ble_end_t end)
{
    static const char *const names[] = {"", "duration", "stopped", "stack", "no-start", "overrun"};
    return (size_t) end < sizeof names / sizeof names[0] ? names[end] : "unknown";
}

const char *cap_ble_scan_mode_name(cap_ble_scan_mode_t mode)
{
    static const char *const names[] = {"passive", "active"};
    return (size_t) mode < sizeof names / sizeof names[0] ? names[mode] : "";
}

int32_t cap_ble_scan_mode_parse(const char *name)
{
    for (int32_t mode = CAP_BLE_SCAN_PASSIVE; name && mode <= CAP_BLE_SCAN_ACTIVE; mode++)
        if (!strcmp(name, cap_ble_scan_mode_name((cap_ble_scan_mode_t) mode))) return mode;
    return CAP_BLE_ERR_ARGUMENT;
}

const char *cap_ble_error_name(int32_t code)
{
    static const char *const names[] = {"argument", "no-radio", "busy", "scan", "denied", "no-memory", "stack", "size",
                                        "not-granted", "not-found", "ambiguous", "connection", "handle", "not-permitted",
                                        "att", "pairing-required", "encryption-required", "timeout", "too-long",
                                        "not-ready"};
    if (code >= 0) return "ok";
    return (size_t) -code <= sizeof names / sizeof names[0] ? names[-code - 1] : "unknown";
}

/* ------------------------------------------------------------------------------------------------- JSON -- */

typedef struct {
    char *out;
    size_t room, used;
} json_t;

__attribute__((format(printf, 2, 3))) static void put(json_t *json, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    size_t left = json->used < json->room ? json->room - json->used : 0;
    int wrote = vsnprintf(json->out + (json->room - left), left, format, arguments);
    va_end(arguments);
    json->used += wrote > 0 ? (size_t) wrote : 0;
}

static void put_hex(json_t *json, const uint8_t *bytes, size_t length)
{
    put(json, "\"");
    for (size_t index = 0; index < length; index++) put(json, "%02x", bytes[index]);
    put(json, "\"");
}

static void put_text(json_t *json, const uint8_t *text, size_t length)
{
    put(json, "\"");
    for (size_t index = 0; index < length; index++) {
        uint8_t byte = text[index];
        if (byte == '"' || byte == '\\') put(json, "\\%c", byte);
        else if (byte < 0x20) put(json, "\\u%04x", byte);
        else put(json, "%c", byte);
    }
    put(json, "\"");
}

static void put_uuid(json_t *json, const uint8_t *uuid, size_t length)
{
    char text[37];
    cap_ble_uuid_text(uuid, length, text, sizeof text);
    put(json, "\"%s\"", text);
}

static void put_optional(json_t *json, const char *key, bool present, int value)
{
    if (present) put(json, ",\"%s\":%d", key, value);
    else put(json, ",\"%s\":null", key);
}

static void put_services(json_t *json, const uint8_t *bytes, const cap_ble_advert_t *advert)
{
    for (size_t index = 0; index < advert->service_count; index++) {
        const uint8_t *uuid = bytes + advert->services[index].at;
        const char *name = cap_ble_service_name(uuid, advert->services[index].length);
        put(json, "%s{\"uuid\":", index ? "," : "");
        put_uuid(json, uuid, advert->services[index].length);
        if (name) put(json, ",\"name\":\"%s\"}", name);
        else put(json, ",\"name\":null}");
    }
}

static void put_service_data(json_t *json, const uint8_t *bytes, const cap_ble_advert_t *advert)
{
    for (size_t index = 0; index < advert->service_data_count; index++) {
        put(json, "%s{\"uuid\":", index ? "," : "");
        put_uuid(json, bytes + advert->service_data_uuid[index].at, advert->service_data_uuid[index].length);
        put(json, ",\"data\":");
        put_hex(json, bytes + advert->service_data[index].at, advert->service_data[index].length);
        put(json, "}");
    }
}

int32_t cap_ble_device_json(const cap_ble_device_t *device, char *out, size_t room)
{
    if (!device || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    cap_ble_advert_t advert;
    cap_ble_advert_parse(device->advert, device->advert_length, &advert);
    const uint8_t *bytes = device->advert;
    const uint8_t *address = device->address;
    json_t json = {out, room, 0};
    put(&json, "{\"address\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"address_type\":\"%s\",\"connectable\":%s,"
               "\"rssi\":%d,\"reports\":%u,\"first_seen_ms\":%u,\"last_seen_ms\":%u,\"name\":",
        address[0], address[1], address[2], address[3], address[4], address[5], cap_ble_address_kind(device),
        device->connectable ? "true" : "false", device->rssi, (unsigned) device->reports,
        (unsigned) device->first_seen_ms, (unsigned) device->last_seen_ms);
    if (device->name_length) put_text(&json, device->name, device->name_length);
    else put(&json, "null");
    put(&json, ",\"name_complete\":%s,\"services\":[", device->name_complete ? "true" : "false");
    put_services(&json, bytes, &advert);
    put(&json, "],\"services_complete\":%s,\"service_data\":[", advert.services_complete ? "true" : "false");
    put_service_data(&json, bytes, &advert);
    put(&json, "],\"manufacturer\":");
    if (advert.has_manufacturer) {
        put(&json, "{\"company\":%u,\"data\":", (unsigned) advert.company);
        put_hex(&json, bytes + advert.manufacturer_data.at, advert.manufacturer_data.length);
        put(&json, "}");
    } else {
        put(&json, "null");
    }
    put_optional(&json, "tx_power", advert.has_tx_power, advert.tx_power);
    put_optional(&json, "appearance", advert.has_appearance, advert.appearance);
    put_optional(&json, "flags", advert.has_flags, advert.flags);
    put(&json, ",\"unresolved\":[");
    for (size_t index = 0; index < advert.unresolved_count; index++)
        put(&json, "%s%u", index ? "," : "", (unsigned) advert.unresolved[index]);
    put(&json, "],\"malformed\":%s,\"advert\":", advert.malformed ? "true" : "false");
    put_hex(&json, bytes, device->advert_length);
    put(&json, ",\"response\":");
    put_hex(&json, device->response, device->response_length);
    put(&json, "}");
    return json.used < room ? (int32_t) json.used : CAP_BLE_ERR_SIZE;
}

int32_t cap_ble_status_json(const cap_ble_scan_status_t *status, char *out, size_t room)
{
    if (!status || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"scan\":%ld,\"state\":\"%s\",\"end\":\"%s\",\"stack_code\":%ld,\"duration_ms\":%lu,"
               "\"elapsed_ms\":%lu,\"remaining_ms\":%lu,\"min_rssi\":%d,\"mode\":\"%s\",\"device_count\":%lu,"
               "\"reports\":%lu,\"reports_dropped\":%lu,\"reports_weak\":%lu,\"head\":%lu}",
        (long) status->scan, cap_ble_state_name(status->state), cap_ble_end_name(status->end),
        (long) status->stack_code, (unsigned long) status->duration_ms, (unsigned long) status->elapsed_ms,
        (unsigned long) status->remaining_ms, status->min_rssi, cap_ble_scan_mode_name(status->mode),
        (unsigned long) status->devices, (unsigned long) status->reports, (unsigned long) status->reports_dropped,
        (unsigned long) status->reports_weak, (unsigned long) status->head);
    return json.used < room ? (int32_t) json.used : CAP_BLE_ERR_SIZE;
}

/* -------------------------------------------------------------------------------------- the central role -- */

#define CONNECT_GRACE_MS 1000u    /* past its timeout, a connect the stack has not answered is cancelled */
#define LINK_CLOSING_MS 3000u     /* an ended link the stack has not reported down blocks a new one this long */
#define CONFIGURATION_UUID 0x2902u
#define MTU_DEFAULT 23u

typedef enum { DISCOVERY_SERVICES, DISCOVERY_CHARACTERISTICS, DISCOVERY_DESCRIPTORS } discovery_phase_t;

/* One connection's tables, allocated by the first connect and kept. */
typedef struct {
    cap_ble_service_t services[CAP_BLE_GATT_SERVICES_MAX];
    cap_ble_characteristic_t characteristics[CAP_BLE_CHARACTERISTICS_MAX];
    cap_ble_notification_t ring[CAP_BLE_NOTIFICATIONS_MAX];
    cap_ble_operation_t operation;
} link_tables_t;

static struct {
    int32_t connection;
    cap_ble_link_state_t state;
    cap_ble_link_end_t end;
    int32_t stack_code;
    cap_ble_grant_t grant;
    uint8_t address[6], address_type;
    uint16_t mtu;
    uint32_t requested_ms, timeout_ms, connected_ms, ended_ms, operation_ms;
    bool radio_held;             /* the stack holds an attempt or a link it has not reported ended */
    discovery_phase_t phase;
    size_t cursor;               /* the service, or characteristic, discovery is at */
    size_t first_characteristic; /* the cursor service's first */
    size_t service_count, characteristic_count;
    uint32_t services_unlisted, characteristics_unlisted;
    uint32_t notifications, notifications_dropped, notifications_unknown, head, read_up_to;
    int32_t operation_count;
    cap_ble_subscribe_t subscribing;
    bool encrypted;         /* cap_ble_security_start() finished pairing on this link */
    int32_t security_error; /* 0, or why the latest cap_ble_security_start() failed */
    bool pair_before_discovery;   /* cap_ble_connect_paired(): pair before discovery, not after it succeeds */
} s_link;

static link_tables_t *s_tables;
static bool s_tables_allocating;

static bool link_live(void)
{
    return s_link.state == CAP_BLE_LINK_CONNECTING || s_link.state == CAP_BLE_LINK_PAIRING ||
           s_link.state == CAP_BLE_LINK_DISCOVERING || s_link.state == CAP_BLE_LINK_READY;
}

static bool link_busy(uint32_t now)
{
    return link_live() || s_tables_allocating || (s_link.radio_held && now - s_link.ended_ms < LINK_CLOSING_MS);
}

static bool operation_pending(void)
{
    return s_tables && s_tables->operation.state == CAP_BLE_OPERATION_PENDING;
}

static void operation_finish(int32_t error, uint8_t att_error, uint32_t now)
{
    cap_ble_operation_t *operation = &s_tables->operation;
    operation->state = error ? CAP_BLE_OPERATION_FAILED : CAP_BLE_OPERATION_DONE;
    operation->error = error;
    operation->att_error = att_error;
    operation->elapsed_ms = now - s_link.operation_ms;
}

static void link_finish(cap_ble_link_end_t end, int32_t stack_code, uint32_t now)
{
    s_link.state = CAP_BLE_LINK_ENDED;
    s_link.end = end;
    s_link.stack_code = stack_code;
    s_link.ended_ms = now;
    if (operation_pending()) operation_finish(end == CAP_BLE_LINK_END_TIMEOUT ? CAP_BLE_ERR_TIMEOUT : CAP_BLE_ERR_CONNECTION, 0, now);
}

/* The deadlines the stack can miss, under the lock; true when the link must be dropped. */
static bool link_settle(uint32_t now)
{
    bool late = (s_link.state == CAP_BLE_LINK_CONNECTING &&
                 now - s_link.requested_ms >= s_link.timeout_ms + CONNECT_GRACE_MS) ||
                ((s_link.state == CAP_BLE_LINK_PAIRING || s_link.state == CAP_BLE_LINK_DISCOVERING) &&
                 now - s_link.connected_ms >= CAP_BLE_OPERATION_MAX_MS) ||
                (s_link.state == CAP_BLE_LINK_READY && operation_pending() &&
                 now - s_link.operation_ms >= CAP_BLE_OPERATION_MAX_MS);
    if (late) link_finish(s_link.state == CAP_BLE_LINK_CONNECTING ? CAP_BLE_LINK_END_CONNECT_TIMEOUT : CAP_BLE_LINK_END_TIMEOUT, 0, now);
    return late;
}

/* ------------------------------------------------------------------------------------------- the grant -- */

static int hex_digit(char character)
{
    return character >= '0' && character <= '9' ? character - '0'
         : character >= 'a' && character <= 'f' ? character - 'a' + 10
         : character >= 'A' && character <= 'F' ? character - 'A' + 10 : -1;
}

/* `count` bytes of hex at `text`, most significant first, into `out` from its end (little-endian); false if not hex. */
static bool hex_reversed(const char *text, size_t count, uint8_t *out)
{
    for (size_t index = 0; index < count; index++) {
        int high = hex_digit(text[2 * index]), low = hex_digit(text[2 * index + 1]);
        if (high < 0 || low < 0) return false;
        out[count - 1 - index] = (uint8_t) (high << 4 | low);
    }
    return true;
}

static bool parse_address(const char *text, size_t length, uint8_t out[6])
{
    if (length != 17) return false;
    for (size_t index = 0; index < 6; index++) {
        int high = hex_digit(text[3 * index]), low = hex_digit(text[3 * index + 1]);
        if (high < 0 || low < 0 || (index < 5 && text[3 * index + 2] != ':')) return false;
        out[index] = (uint8_t) (high << 4 | low);
    }
    return true;
}

/* "180f", "0000fe95" or the 36-character form into little-endian bytes. */
static bool parse_uuid(const char *text, size_t length, cap_ble_uuid_t *out)
{
    *out = (cap_ble_uuid_t) {0};
    if (length == 4 || length == 8) {
        out->length = (uint8_t) (length / 2);
        return hex_reversed(text, out->length, out->bytes);
    }
    if (length != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-') return false;
    char digits[32];
    for (size_t from = 0, to = 0; from < 36; from++) {
        if (text[from] != '-') digits[to++] = text[from];
    }
    out->length = 16;
    return hex_reversed(digits, 16, out->bytes);
}

/* A UUID as 16 bytes on the Bluetooth base, so "180f" and its 128-bit form compare equal. */
static void uuid_widen(const cap_ble_uuid_t *uuid, uint8_t out[16])
{
    if (uuid->length == 16) {
        memcpy(out, uuid->bytes, 16);
        return;
    }
    memcpy(out, BASE_UUID, 16);
    memcpy(out + 12, uuid->bytes, uuid->length);
}

static bool uuid_equal(const cap_ble_uuid_t *first, const cap_ble_uuid_t *second)
{
    uint8_t wide_first[16], wide_second[16];
    uuid_widen(first, wide_first);
    uuid_widen(second, wide_second);
    return !memcmp(wide_first, wide_second, 16);
}

static bool grant_covers(const cap_ble_grant_t *grant, const cap_ble_uuid_t *uuid)
{
    for (size_t index = 0; index < grant->service_count; index++) {
        if (uuid_equal(&grant->services[index], uuid)) return true;
    }
    return false;
}

static bool pattern_character(char character) { return character > ' ' && character < 0x7f && character != '/' && character != ','; }

int32_t cap_ble_grant_parse(const char *text, const char *owner, cap_ble_grant_t *out)
{
    if (!text || !out || !owner_valid(owner)) return CAP_BLE_ERR_ARGUMENT;
    const char *slash = strchr(text, '/');
    size_t target = slash ? (size_t) (slash - text) : 0;
    if (!target || target >= CAP_BLE_PATTERN_BYTES || strlen(text) > CAP_BLE_GRANT_TEXT_MAX) return CAP_BLE_ERR_ARGUMENT;
    *out = (cap_ble_grant_t) {0};
    snprintf(out->owner, sizeof out->owner, "%s", owner);
    out->by_address = parse_address(text, target, out->address);
    for (size_t index = 0; !out->by_address && index < target; index++) {
        if (!pattern_character(text[index])) return CAP_BLE_ERR_ARGUMENT;
        out->name_pattern[index] = text[index];
    }
    for (const char *at = slash + 1;;) {
        size_t length = strcspn(at, ",");
        if (out->service_count == CAP_BLE_GRANT_SERVICES_MAX || !parse_uuid(at, length, &out->services[out->service_count]))
            return CAP_BLE_ERR_ARGUMENT;
        out->service_count++;
        if (!at[length]) return 0;
        at += length + 1;
    }
}

/* plugc's table for the set (plugin_set.c, from each manifest's `hardware.ble`); a set with no grant links these. */
__attribute__((weak)) const cap_ble_grant_entry_t ble_grants[1];
__attribute__((weak)) const size_t ble_grant_count;

int32_t cap_ble_grant_for(const char *plugin_id, cap_ble_grant_t *out)
{
    for (size_t index = 0; plugin_id && out && index < ble_grant_count; index++) {
        if (!strcmp(ble_grants[index].owner, plugin_id))
            return cap_ble_grant_parse(ble_grants[index].text, plugin_id, out) ? CAP_BLE_ERR_NOT_GRANTED : 0;
    }
    return CAP_BLE_ERR_NOT_GRANTED;
}

/* `pattern` against a name: `*` matches any run, every other character itself. */
static bool pattern_matches(const char *pattern, const uint8_t *name, size_t length)
{
    const char *star = NULL;
    size_t at = 0, resume = 0;
    while (at < length) {
        if (*pattern == '*') {
            star = pattern++;
            resume = at;
        } else if (*pattern && (uint8_t) *pattern == name[at]) {
            pattern++;
            at++;
        } else if (star) {
            pattern = star + 1;
            at = ++resume;
        } else {
            return false;
        }
    }
    while (*pattern == '*') pattern++;
    return !*pattern;
}

/* The latest scan's entry for `address`, or NULL; under the lock. */
static const cap_ble_device_t *scanned(const uint8_t address[6])
{
    for (size_t index = 0; s_devices && index < s_scan.device_count; index++) {
        if (!memcmp(s_devices[index].address, address, 6)) return &s_devices[index];
    }
    return NULL;
}

/* The address the grant allows `address` (or, NULL, its target) to mean, and its type; 0 or why not. Under the lock. */
static int32_t resolve_target(const cap_ble_grant_t *grant, const uint8_t *address, uint8_t out[6], uint8_t *type)
{
    if (grant->by_address) {
        if (address && memcmp(address, grant->address, 6)) return CAP_BLE_ERR_NOT_GRANTED;
        memcpy(out, grant->address, 6);
    } else {
        size_t matches = 0;
        for (size_t index = 0; s_devices && index < s_scan.device_count; index++) {
            const cap_ble_device_t *device = &s_devices[index];
            if ((address && memcmp(address, device->address, 6)) ||
                !pattern_matches(grant->name_pattern, device->name, device->name_length))
                continue;
            if (!matches++) memcpy(out, device->address, 6);
        }
        if (!matches) return address ? CAP_BLE_ERR_NOT_GRANTED : CAP_BLE_ERR_NOT_FOUND;
        if (matches > 1) return CAP_BLE_ERR_AMBIGUOUS;
    }
    const cap_ble_device_t *device = scanned(out);
    *type = device ? device->address_type : CAP_BLE_ADDRESS_PUBLIC;
    return 0;
}

/* ------------------------------------------------------------------------------------------ connecting -- */

/* The tables allocated by the first connect, outside the lock; returns with the lock held, 0 or why not. */
static int32_t claim_link_tables(void)
{
    const cap_ble_backend_t *backend = cap_ble_platform();
    table_lock();
    bool allocate = !s_tables && !link_busy(backend->now_ms()) && !live();
    s_tables_allocating |= allocate;
    table_unlock();
    link_tables_t *tables = allocate ? backend->allocate(sizeof *tables) : NULL;
    table_lock();
    if (allocate) {
        s_tables = tables;
        s_tables_allocating = false;
    }
    if (live() || link_busy(backend->now_ms())) return CAP_BLE_ERR_BUSY;
    return s_tables ? 0 : CAP_BLE_ERR_NO_MEMORY;
}

static int32_t connect_internal(const cap_ble_grant_t *grant, const uint8_t *address, uint32_t timeout_ms,
                                bool pair_first)
{
    const cap_ble_backend_t *backend = cap_ble_platform();
    if (!grant || !owner_valid(grant->owner) || !grant->service_count ||
        grant->service_count > CAP_BLE_GRANT_SERVICES_MAX || !timeout_ms || timeout_ms > CAP_BLE_CONNECT_MAX_MS)
        return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    int32_t refused = claim_link_tables();
    uint8_t target[6], type = CAP_BLE_ADDRESS_PUBLIC;
    if (!refused) refused = resolve_target(grant, address, target, &type);
    if (refused) {
        table_unlock();
        return refused;
    }
    int32_t connection = s_link.connection == INT32_MAX ? 1 : s_link.connection + 1;
    int32_t operations = s_link.operation_count;   /* operation ids never repeat while the image runs */
    memset(&s_link, 0, sizeof s_link);
    memset(s_tables, 0, sizeof *s_tables);
    s_link.connection = connection;
    s_link.operation_count = operations;
    s_link.state = CAP_BLE_LINK_CONNECTING;
    s_link.grant = *grant;
    memcpy(s_link.address, target, 6);
    s_link.address_type = type;
    s_link.mtu = MTU_DEFAULT;
    s_link.timeout_ms = timeout_ms;
    s_link.requested_ms = backend->now_ms();
    s_link.radio_held = true;
    s_link.pair_before_discovery = pair_first;
    table_unlock();

    uint8_t on_air[6];
    for (size_t byte = 0; byte < 6; byte++) on_air[byte] = target[5 - byte];
    int32_t began = backend->open_link(on_air, type, timeout_ms);
    if (began < 0) {
        table_lock();
        s_link.radio_held = false;
        if (s_link.connection == connection && link_live()) link_finish(CAP_BLE_LINK_END_CONNECT_FAILED, began, backend->now_ms());
        table_unlock();
        return began;
    }
    return connection;
}

int32_t cap_ble_connect(const cap_ble_grant_t *grant, const uint8_t *address, uint32_t timeout_ms)
{
    return connect_internal(grant, address, timeout_ms, false);
}

int32_t cap_ble_connect_paired(const cap_ble_grant_t *grant, const uint8_t *address, uint32_t timeout_ms)
{
    return connect_internal(grant, address, timeout_ms, true);
}

/* The connection, its owner and its state checked for an operation, under the lock; 0 or why not. */
static int32_t link_check(int32_t connection, const char *owner)
{
    if (connection <= 0 || connection != s_link.connection || s_link.state == CAP_BLE_LINK_ENDED) return CAP_BLE_ERR_CONNECTION;
    if (strncmp(owner, s_link.grant.owner, CAP_BLE_OWNER_BYTES)) return CAP_BLE_ERR_DENIED;
    return s_link.state == CAP_BLE_LINK_READY ? 0 : CAP_BLE_ERR_NOT_READY;
}

int32_t cap_ble_disconnect(int32_t connection, const char *owner)
{
    if (!owner_valid(owner)) return CAP_BLE_ERR_ARGUMENT;
    table_lock();
    int32_t result = connection <= 0 || connection != s_link.connection                  ? CAP_BLE_ERR_CONNECTION
                   : strncmp(owner, s_link.grant.owner, CAP_BLE_OWNER_BYTES) != 0 ? CAP_BLE_ERR_DENIED : 0;
    bool drop = result == 0 && link_live();
    if (drop) link_finish(CAP_BLE_LINK_END_REQUESTED, 0, cap_ble_platform()->now_ms());
    table_unlock();
    if (drop) cap_ble_platform()->close_link();
    return result;
}

int32_t cap_ble_security_start(int32_t connection, const char *owner)
{
    if (!owner_valid(owner)) return CAP_BLE_ERR_ARGUMENT;
    table_lock();
    int32_t result = link_check(connection, owner);
    table_unlock();
    return result ? result : cap_ble_platform()->start_security();
}

static size_t link_release(const char *owner)
{
    table_lock();
    int32_t connection = link_live() && !strncmp(owner, s_link.grant.owner, CAP_BLE_OWNER_BYTES) ? s_link.connection : 0;
    table_unlock();
    return connection && cap_ble_disconnect(connection, owner) == 0;
}

int32_t cap_ble_link_status(cap_ble_link_status_t *out)
{
    if (!out) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    uint32_t now = cap_ble_platform()->now_ms();
    *out = (cap_ble_link_status_t) {
        .connection = s_link.connection, .state = s_link.state, .end = s_link.end, .stack_code = s_link.stack_code,
        .address_type = s_link.address_type, .mtu = s_link.mtu,
        .elapsed_ms = s_link.connection ? (s_link.state == CAP_BLE_LINK_ENDED ? s_link.ended_ms : now) - s_link.requested_ms : 0,
        .services = (uint32_t) s_link.service_count, .services_unlisted = s_link.services_unlisted,
        .characteristics = (uint32_t) s_link.characteristic_count,
        .characteristics_unlisted = s_link.characteristics_unlisted, .notifications = s_link.notifications,
        .notifications_dropped = s_link.notifications_dropped, .notifications_unknown = s_link.notifications_unknown,
        .head = s_link.head, .operation = s_tables ? s_tables->operation.operation : 0,
        .operation_state = s_tables ? s_tables->operation.state : 0,
        .encrypted = s_link.encrypted, .security_error = s_link.security_error,
    };
    memcpy(out->address, s_link.address, 6);
    table_unlock();
    return 0;
}

/* Up to `room` entries from `from` of the services (or characteristics) discovery filled; their count, or why not. */
static int32_t table_read(int32_t connection, size_t from, void *out, size_t room, bool services)
{
    if (room && !out) return CAP_BLE_ERR_ARGUMENT;
    table_lock();
    int32_t count = connection <= 0 || connection != s_link.connection ? CAP_BLE_ERR_CONNECTION
                  : s_link.state == CAP_BLE_LINK_CONNECTING || s_link.state == CAP_BLE_LINK_DISCOVERING ? CAP_BLE_ERR_NOT_READY : 0;
    size_t kept = services ? s_link.service_count : s_link.characteristic_count;
    for (size_t index = from; count >= 0 && index < kept && (size_t) count < room; index++, count++) {
        if (services) ((cap_ble_service_t *) out)[count] = s_tables->services[index];
        else ((cap_ble_characteristic_t *) out)[count] = s_tables->characteristics[index];
    }
    table_unlock();
    return count;
}

int32_t cap_ble_services_read(int32_t connection, size_t from, cap_ble_service_t *out, size_t room)
{
    return table_read(connection, from, out, room, true);
}

int32_t cap_ble_characteristics_read(int32_t connection, size_t from, cap_ble_characteristic_t *out, size_t room)
{
    return table_read(connection, from, out, room, false);
}

/* ----------------------------------------------------------------------------------------- operations -- */

/* The listed characteristic whose value handle is `handle`, or NULL; under the lock. */
static cap_ble_characteristic_t *characteristic_at(uint16_t handle)
{
    for (size_t index = 0; s_tables && index < s_link.characteristic_count; index++) {
        if (s_tables->characteristics[index].value_handle == handle) return &s_tables->characteristics[index];
    }
    return NULL;
}

/* An operation of `kind` on `handle` begun, needing one of the `properties`, under the lock; its id or why not. */
static int32_t operation_begin(int32_t connection, uint16_t handle, const char *owner, cap_ble_operation_kind_t kind,
                               uint8_t properties)
{
    int32_t refused = owner_valid(owner) ? link_check(connection, owner) : CAP_BLE_ERR_ARGUMENT;
    if (refused) return refused;
    if (operation_pending()) return CAP_BLE_ERR_BUSY;
    const cap_ble_characteristic_t *characteristic = characteristic_at(handle);
    if (!characteristic) return CAP_BLE_ERR_HANDLE;
    if (!(characteristic->properties & properties)) return CAP_BLE_ERR_NOT_PERMITTED;
    s_link.operation_count = s_link.operation_count == INT32_MAX ? 1 : s_link.operation_count + 1;
    s_tables->operation = (cap_ble_operation_t) {.operation = s_link.operation_count, .kind = kind,
                                                 .state = CAP_BLE_OPERATION_PENDING, .handle = handle};
    s_link.operation_ms = cap_ble_platform()->now_ms();
    return s_link.operation_count;
}

/* The backend's answer to a begun operation: its id, or the refusal with the operation failed. */
static int32_t operation_sent(int32_t operation, int32_t stack_code, bool done)
{
    if (!stack_code && !done) return operation;
    table_lock();
    if (operation_pending() && s_tables->operation.operation == operation)
        operation_finish(stack_code ? CAP_BLE_ERR_STACK : 0, 0, cap_ble_platform()->now_ms());
    table_unlock();
    return stack_code ? CAP_BLE_ERR_STACK : operation;
}

int32_t cap_ble_value_read(int32_t connection, uint16_t handle, const char *owner)
{
    settle_now();
    table_lock();
    int32_t operation = operation_begin(connection, handle, owner, CAP_BLE_OPERATION_READ, CAP_BLE_PROPERTY_READ);
    table_unlock();
    return operation < 0 ? operation : operation_sent(operation, cap_ble_platform()->read_value(handle), false);
}

int32_t cap_ble_value_write(int32_t connection, uint16_t handle, const uint8_t *data, size_t length, bool response,
                            const char *owner)
{
    if (length && !data) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    int32_t operation = owner_valid(owner) ? link_check(connection, owner) : CAP_BLE_ERR_ARGUMENT;
    if (!operation && (length > CAP_BLE_VALUE_MAX || length + 3 > s_link.mtu)) operation = CAP_BLE_ERR_TOO_LONG;
    if (!operation) operation = operation_begin(connection, handle, owner, CAP_BLE_OPERATION_WRITE,
                                                response ? CAP_BLE_PROPERTY_WRITE : CAP_BLE_PROPERTY_WRITE_NO_RESPONSE);
    table_unlock();
    if (operation < 0) return operation;
    return operation_sent(operation, cap_ble_platform()->write_value(handle, data, length, response), !response);
}

int32_t cap_ble_subscribe(int32_t connection, uint16_t handle, cap_ble_subscribe_t mode, const char *owner)
{
    if (mode != CAP_BLE_SUBSCRIBE_OFF && mode != CAP_BLE_SUBSCRIBE_NOTIFY && mode != CAP_BLE_SUBSCRIBE_INDICATE)
        return CAP_BLE_ERR_ARGUMENT;
    uint8_t properties = mode == CAP_BLE_SUBSCRIBE_NOTIFY   ? CAP_BLE_PROPERTY_NOTIFY
                       : mode == CAP_BLE_SUBSCRIBE_INDICATE ? CAP_BLE_PROPERTY_INDICATE
                                                            : CAP_BLE_PROPERTY_NOTIFY | CAP_BLE_PROPERTY_INDICATE;
    settle_now();
    table_lock();
    const cap_ble_characteristic_t *characteristic = characteristic_at(handle);
    uint16_t configuration = characteristic ? characteristic->configuration_handle : 0;
    int32_t operation = operation_begin(connection, handle, owner, CAP_BLE_OPERATION_SUBSCRIBE,
                                        configuration ? properties : 0);
    if (operation > 0) s_link.subscribing = mode;
    table_unlock();
    if (operation < 0) return operation;
    const uint8_t value[2] = {(uint8_t) mode, 0};
    return operation_sent(operation, cap_ble_platform()->write_value(configuration, value, sizeof value, true), false);
}

int32_t cap_ble_operation_result(int32_t connection, int32_t operation, cap_ble_operation_t *out)
{
    if (!out) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    int32_t result = connection <= 0 || connection != s_link.connection ? CAP_BLE_ERR_CONNECTION
                   : operation <= 0 || operation != s_tables->operation.operation ? CAP_BLE_ERR_ARGUMENT : 0;
    if (!result) {
        *out = s_tables->operation;
        if (out->state == CAP_BLE_OPERATION_PENDING) out->elapsed_ms = cap_ble_platform()->now_ms() - s_link.operation_ms;
    }
    table_unlock();
    return result;
}

/* Under the table lock: the notifications after `since`, oldest first, past any the ring overwrote. */
static int32_t ring_copy(uint32_t since, cap_ble_notification_t *out, size_t room, uint32_t *next, uint32_t *skipped)
{
    uint32_t oldest = s_link.head > CAP_BLE_NOTIFICATIONS_MAX ? s_link.head - CAP_BLE_NOTIFICATIONS_MAX + 1 : 1;
    uint32_t cursor = since + 1 < oldest ? oldest - 1 : since;
    *skipped = cursor - since;
    int32_t count = 0;
    while ((size_t) count < room && cursor < s_link.head) out[count++] = s_tables->ring[cursor++ % CAP_BLE_NOTIFICATIONS_MAX];
    if (cursor > s_link.read_up_to) s_link.read_up_to = cursor;
    *next = cursor;
    return count;
}

int32_t cap_ble_notifications_read(int32_t connection, uint32_t since, cap_ble_notification_t *out, size_t room,
                                   uint32_t *next, uint32_t *skipped)
{
    if (!next || !skipped || (room && !out)) return CAP_BLE_ERR_ARGUMENT;
    settle_now();
    table_lock();
    int32_t count = connection <= 0 || connection != s_link.connection ? CAP_BLE_ERR_CONNECTION
                  : since > s_link.head ? CAP_BLE_ERR_ARGUMENT : ring_copy(since, out, room, next, skipped);
    table_unlock();
    return count;
}

/* -------------------------------------------------------------------------------- the backend's, linked -- */

/* The link's end for an HCI disconnect reason (Core Specification Vol 1 Part F). */
static cap_ble_link_end_t end_for(int32_t hci_reason)
{
    switch (hci_reason) {
    case 0x05: case 0x06: return CAP_BLE_LINK_END_PAIRING;   /* authentication failure, PIN or key missing */
    case 0x08: return CAP_BLE_LINK_END_LINK_LOST;            /* connection timeout */
    case 0x13: case 0x14: case 0x15: return CAP_BLE_LINK_END_PEER;   /* remote user, low resources, power off */
    case 0x3E: return CAP_BLE_LINK_END_CONNECT_FAILED;       /* failed to be established */
    default: return CAP_BLE_LINK_END_STACK;
    }
}

/* A discovery procedure the backend would not begin: the link fails, and is dropped. */
static void discovery_began(int32_t stack_code)
{
    if (!stack_code) return;
    table_lock();
    bool drop = s_link.state == CAP_BLE_LINK_DISCOVERING;
    if (drop) link_finish(CAP_BLE_LINK_END_DISCOVERY_FAILED, stack_code, cap_ble_platform()->now_ms());
    table_unlock();
    if (drop) cap_ble_platform()->close_link();
}

/* cap_ble_connect_paired's own link, just connected: asks the stack to pair, outside the lock, and ends the
 * link by name if the stack refuses to even begin it. */
static void start_pairing_or_end(void)
{
    int32_t refused = cap_ble_platform()->start_security();
    if (!refused) return;
    table_lock();
    if (s_link.state == CAP_BLE_LINK_PAIRING) link_finish(CAP_BLE_LINK_END_PAIRING, refused, cap_ble_platform()->now_ms());
    table_unlock();
    cap_ble_platform()->close_link();
}

void cap_ble_backend_connected(int32_t stack_code, uint16_t mtu)
{
    table_lock();
    uint32_t now = cap_ble_platform()->now_ms();
    bool waited = s_link.state == CAP_BLE_LINK_CONNECTING;
    bool pair_first = waited && s_link.pair_before_discovery;
    if (stack_code) {
        s_link.radio_held = false;
        if (waited) link_finish(stack_code == CAP_BLE_ERR_TIMEOUT ? CAP_BLE_LINK_END_CONNECT_TIMEOUT : CAP_BLE_LINK_END_CONNECT_FAILED,
                                stack_code == CAP_BLE_ERR_TIMEOUT ? 0 : stack_code, now);
    } else if (waited) {
        s_link.state = pair_first ? CAP_BLE_LINK_PAIRING : CAP_BLE_LINK_DISCOVERING;
        s_link.phase = DISCOVERY_SERVICES;
        s_link.connected_ms = now;
        s_link.mtu = mtu >= MTU_DEFAULT ? mtu : MTU_DEFAULT;
    }
    table_unlock();
    if (stack_code || waited) {   /* a stack_code already ended it above; nothing below applies */
        if (!stack_code && pair_first) start_pairing_or_end();
        else if (!stack_code) discovery_began(cap_ble_platform()->discover_services());
    } else {
        cap_ble_platform()->close_link();   /* a link nobody waits for any more */
    }
}

void cap_ble_backend_disconnected(int32_t hci_reason, int32_t stack_code)
{
    table_lock();
    s_link.radio_held = false;
    if (link_live()) link_finish(end_for(hci_reason), hci_reason >= 0 ? hci_reason : stack_code, cap_ble_platform()->now_ms());
    table_unlock();
}

void cap_ble_backend_mtu(uint16_t mtu)
{
    table_lock();
    if (link_live() && mtu >= MTU_DEFAULT) s_link.mtu = mtu;
    table_unlock();
}

void cap_ble_backend_security_changed(int32_t status)
{
    table_lock();
    bool was_pairing = s_link.state == CAP_BLE_LINK_PAIRING;
    if (was_pairing && status == 0) {
        s_link.state = CAP_BLE_LINK_DISCOVERING;
        s_link.phase = DISCOVERY_SERVICES;
        s_link.encrypted = true;
        s_link.security_error = 0;
    } else if (was_pairing) {
        link_finish(CAP_BLE_LINK_END_PAIRING, status, cap_ble_platform()->now_ms());
    } else if (link_live()) {
        s_link.encrypted = status == 0;
        s_link.security_error = status;
    }
    table_unlock();
    if (was_pairing && status == 0) discovery_began(cap_ble_platform()->discover_services());
    else if (was_pairing) cap_ble_platform()->close_link();
}

static bool uuid_from(const uint8_t *bytes, size_t length, cap_ble_uuid_t *out)
{
    if (!bytes || (length != 2 && length != 4 && length != 16)) return false;
    *out = (cap_ble_uuid_t) {.length = (uint8_t) length};
    memcpy(out->bytes, bytes, length);
    return true;
}

static bool discovering(discovery_phase_t phase)
{
    return s_link.state == CAP_BLE_LINK_DISCOVERING && s_link.phase == phase && s_tables;
}

void cap_ble_backend_service(const uint8_t *uuid, size_t length, uint16_t start_handle, uint16_t end_handle)
{
    cap_ble_uuid_t read;
    if (!uuid_from(uuid, length, &read)) return;
    table_lock();
    if (discovering(DISCOVERY_SERVICES) && s_link.service_count == CAP_BLE_GATT_SERVICES_MAX) {
        s_link.services_unlisted++;
    } else if (discovering(DISCOVERY_SERVICES)) {
        s_tables->services[s_link.service_count++] = (cap_ble_service_t) {
            .uuid = read, .start_handle = start_handle, .end_handle = end_handle,
            .granted = grant_covers(&s_link.grant, &read)};
    }
    table_unlock();
}

void cap_ble_backend_characteristic(const uint8_t *uuid, size_t length, uint16_t value_handle, uint8_t properties)
{
    cap_ble_uuid_t read;
    if (!uuid_from(uuid, length, &read)) return;
    table_lock();
    if (discovering(DISCOVERY_CHARACTERISTICS) && s_link.characteristic_count == CAP_BLE_CHARACTERISTICS_MAX) {
        s_link.characteristics_unlisted++;
    } else if (discovering(DISCOVERY_CHARACTERISTICS)) {
        s_tables->characteristics[s_link.characteristic_count++] = (cap_ble_characteristic_t) {
            .uuid = read, .service = (uint8_t) s_link.cursor, .properties = properties, .value_handle = value_handle,
            .end_handle = s_tables->services[s_link.cursor].end_handle};
    }
    table_unlock();
}

void cap_ble_backend_descriptor(const uint8_t *uuid, size_t length, uint16_t handle)
{
    uint16_t value;
    table_lock();
    if (discovering(DISCOVERY_DESCRIPTORS) && uuid && short_uuid(uuid, length, &value) && value == CONFIGURATION_UUID)
        s_tables->characteristics[s_link.cursor].configuration_handle = handle;
    table_unlock();
}

/* Each of the cursor service's characteristics ends where the next one's declaration begins. */
static void close_characteristics(void)
{
    for (size_t index = s_link.first_characteristic; index + 1 < s_link.characteristic_count; index++) {
        cap_ble_characteristic_t *characteristic = &s_tables->characteristics[index];
        uint16_t next = s_tables->characteristics[index + 1].value_handle;
        characteristic->end_handle = next >= characteristic->value_handle + 2 ? (uint16_t) (next - 2) : characteristic->value_handle;
    }
}

static bool needs_descriptor(const cap_ble_characteristic_t *characteristic)
{
    return characteristic->properties & (CAP_BLE_PROPERTY_NOTIFY | CAP_BLE_PROPERTY_INDICATE) &&
           characteristic->value_handle < characteristic->end_handle;
}

/* The next discovery step, under the lock: the range to discover in `*start..*end` and its phase, or READY. */
static bool discovery_next(uint16_t *start, uint16_t *end)
{
    if (s_link.phase == DISCOVERY_SERVICES) s_link.phase = DISCOVERY_CHARACTERISTICS;
    else s_link.cursor++;
    if (s_link.phase == DISCOVERY_CHARACTERISTICS) {
        while (s_link.cursor < s_link.service_count && !s_tables->services[s_link.cursor].granted) s_link.cursor++;
        if (s_link.cursor < s_link.service_count) {
            s_link.first_characteristic = s_link.characteristic_count;
            *start = s_tables->services[s_link.cursor].start_handle;
            *end = s_tables->services[s_link.cursor].end_handle;
            return true;
        }
        s_link.phase = DISCOVERY_DESCRIPTORS;
        s_link.cursor = 0;
    }
    while (s_link.cursor < s_link.characteristic_count && !needs_descriptor(&s_tables->characteristics[s_link.cursor]))
        s_link.cursor++;
    if (s_link.cursor < s_link.characteristic_count) {
        *start = (uint16_t) (s_tables->characteristics[s_link.cursor].value_handle + 1);
        *end = s_tables->characteristics[s_link.cursor].end_handle;
        return true;
    }
    s_link.state = CAP_BLE_LINK_READY;
    return false;
}

void cap_ble_backend_discovered(int32_t stack_code)
{
    table_lock();
    if (s_link.state != CAP_BLE_LINK_DISCOVERING) {
        table_unlock();
        return;
    }
    if (stack_code) {
        table_unlock();
        discovery_began(stack_code);
        return;
    }
    if (s_link.phase == DISCOVERY_CHARACTERISTICS) close_characteristics();
    uint16_t start = 0, end = 0;
    bool more = discovery_next(&start, &end);
    discovery_phase_t phase = s_link.phase;
    table_unlock();
    if (!more) return;
    const cap_ble_backend_t *backend = cap_ble_platform();
    discovery_began(phase == DISCOVERY_CHARACTERISTICS ? backend->discover_characteristics(start, end)
                                                       : backend->discover_descriptors(start, end));
}

void cap_ble_backend_value(uint16_t offset, const uint8_t *data, size_t length)
{
    if (length && !data) return;
    table_lock();
    cap_ble_operation_t *operation = s_tables ? &s_tables->operation : NULL;
    if (operation_pending() && operation->kind == CAP_BLE_OPERATION_READ) {
        for (size_t index = 0; index < length && offset + index < CAP_BLE_VALUE_MAX; index++)
            operation->value[offset + index] = data[index];
        size_t whole = offset + length;
        if (whole > operation->length) operation->length = (uint16_t) (whole > UINT16_MAX ? UINT16_MAX : whole);
        operation->truncated = operation->length > CAP_BLE_VALUE_MAX;
    }
    table_unlock();
}

/* The refusal an ATT error (Core Specification Vol 3 Part F 3.4.1.1) names. */
static int32_t error_for_att(uint8_t att_error)
{
    switch (att_error) {
    case 0x05: case 0x08: return CAP_BLE_ERR_PAIRING;      /* insufficient authentication, authorization */
    case 0x0C: case 0x0F: return CAP_BLE_ERR_ENCRYPTION;   /* insufficient encryption key size, encryption */
    default: return CAP_BLE_ERR_ATT;
    }
}

void cap_ble_backend_completed(int32_t stack_code, uint8_t att_error)
{
    table_lock();
    if (operation_pending()) {
        int32_t error = att_error ? error_for_att(att_error) : stack_code ? CAP_BLE_ERR_STACK : 0;
        operation_finish(error, att_error, cap_ble_platform()->now_ms());
        cap_ble_characteristic_t *characteristic = characteristic_at(s_tables->operation.handle);
        if (!error && s_tables->operation.kind == CAP_BLE_OPERATION_SUBSCRIBE && characteristic)
            characteristic->subscribed = s_link.subscribing;
    }
    table_unlock();
}

void cap_ble_backend_notification(uint16_t handle, const uint8_t *data, size_t length, bool indication)
{
    if (length && !data) return;
    table_lock();
    uint32_t now = cap_ble_platform()->now_ms();
    if ((s_link.state == CAP_BLE_LINK_READY || s_link.state == CAP_BLE_LINK_DISCOVERING ||
        s_link.state == CAP_BLE_LINK_PAIRING) && s_tables) {
        s_link.notifications++;
        if (!characteristic_at(handle)) {
            s_link.notifications_unknown++;
        } else {
            cap_ble_notification_t *slot = &s_tables->ring[s_link.head % CAP_BLE_NOTIFICATIONS_MAX];
            if (slot->sequence > s_link.read_up_to) s_link.notifications_dropped++;
            *slot = (cap_ble_notification_t) {.sequence = ++s_link.head, .handle = handle, .indication = indication,
                                              .at_ms = now - s_link.requested_ms,
                                              .length = (uint16_t) (length > UINT16_MAX ? UINT16_MAX : length),
                                              .truncated = length > CAP_BLE_VALUE_MAX};
            memcpy(slot->value, data, length < CAP_BLE_VALUE_MAX ? length : CAP_BLE_VALUE_MAX);
        }
    }
    table_unlock();
}

/* -------------------------------------------------------------------------------------- names and JSON -- */

const char *cap_ble_link_state_name(cap_ble_link_state_t state)
{
    static const char *const names[] = {"idle", "connecting", "pairing", "discovering", "ready", "ended"};
    return (size_t) state < sizeof names / sizeof names[0] ? names[state] : "unknown";
}

const char *cap_ble_link_end_name(cap_ble_link_end_t end)
{
    static const char *const names[] = {"", "requested", "connect-timeout", "connect-failed", "peer", "link-lost",
                                        "pairing-required", "timeout", "discovery-failed", "stack"};
    return (size_t) end < sizeof names / sizeof names[0] ? names[end] : "unknown";
}

const char *cap_ble_operation_kind_name(cap_ble_operation_kind_t kind)
{
    static const char *const names[] = {"", "read", "write", "subscribe"};
    return (size_t) kind < sizeof names / sizeof names[0] ? names[kind] : "unknown";
}

const char *cap_ble_operation_state_name(cap_ble_operation_state_t state)
{
    static const char *const names[] = {"", "pending", "done", "failed"};
    return (size_t) state < sizeof names / sizeof names[0] ? names[state] : "unknown";
}

const char *cap_ble_subscribe_name(cap_ble_subscribe_t mode)
{
    static const char *const names[] = {"off", "notify", "indicate"};
    return (size_t) mode < sizeof names / sizeof names[0] ? names[mode] : "unknown";
}

/* The ATT error's name (Core Specification Vol 3 Part F 3.4.1.1), "" for 0, "application" for 0x80..0x9F. */
static const char *att_error_name(uint8_t att_error)
{
    static const char *const names[] = {"", "invalid-handle", "read-not-permitted", "write-not-permitted",
                                        "invalid-pdu", "insufficient-authentication", "request-not-supported",
                                        "invalid-offset", "insufficient-authorization", "prepare-queue-full",
                                        "attribute-not-found", "attribute-not-long",
                                        "insufficient-encryption-key-size", "invalid-attribute-value-length",
                                        "unlikely-error", "insufficient-encryption", "unsupported-group-type",
                                        "insufficient-resources", "database-out-of-sync", "value-not-allowed"};
    if (att_error < sizeof names / sizeof names[0]) return names[att_error];
    return att_error >= 0x80 && att_error <= 0x9F ? "application" : "unknown";
}

static void put_name(json_t *json, const char *name)
{
    if (name) put(json, "\"%s\"", name);
    else put(json, "null");
}

static int32_t json_done(const json_t *json) { return json->used < json->room ? (int32_t) json->used : CAP_BLE_ERR_SIZE; }

int32_t cap_ble_link_json(const cap_ble_link_status_t *status, char *out, size_t room)
{
    if (!status || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    const uint8_t *address = status->address;
    put(&json, "{\"connection\":%ld,\"state\":\"%s\",\"end\":\"%s\",\"stack_code\":%ld,"
               "\"address\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"address_type\":\"%s\",\"mtu\":%u,\"elapsed_ms\":%lu,"
               "\"service_count\":%lu,\"services_unlisted\":%lu,\"characteristic_count\":%lu,"
               "\"characteristics_unlisted\":%lu,\"notifications\":%lu,\"notifications_dropped\":%lu,"
               "\"notifications_unknown\":%lu,\"head\":%lu,\"operation\":%ld,\"operation_state\":\"%s\"}",
        (long) status->connection, cap_ble_link_state_name(status->state), cap_ble_link_end_name(status->end),
        (long) status->stack_code, address[0], address[1], address[2], address[3], address[4], address[5],
        status->connection ? kind_of(status->address_type, address) : "", (unsigned) status->mtu,
        (unsigned long) status->elapsed_ms, (unsigned long) status->services, (unsigned long) status->services_unlisted,
        (unsigned long) status->characteristics, (unsigned long) status->characteristics_unlisted,
        (unsigned long) status->notifications, (unsigned long) status->notifications_dropped,
        (unsigned long) status->notifications_unknown, (unsigned long) status->head, (long) status->operation,
        cap_ble_operation_state_name(status->operation_state));
    return json_done(&json);
}

int32_t cap_ble_service_json(const cap_ble_service_t *service, char *out, size_t room)
{
    if (!service || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"uuid\":");
    put_uuid(&json, service->uuid.bytes, service->uuid.length);
    put(&json, ",\"name\":");
    put_name(&json, cap_ble_service_name(service->uuid.bytes, service->uuid.length));
    put(&json, ",\"start_handle\":%u,\"end_handle\":%u,\"granted\":%s}", (unsigned) service->start_handle,
        (unsigned) service->end_handle, service->granted ? "true" : "false");
    return json_done(&json);
}

int32_t cap_ble_characteristic_json(const cap_ble_characteristic_t *characteristic, const cap_ble_service_t *service,
                                    char *out, size_t room)
{
    static const char *const PROPERTIES[] = {"broadcast", "read", "write-no-response", "write", "notify", "indicate",
                                             "signed-write", "extended"};
    if (!characteristic || !service || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"service\":");
    put_uuid(&json, service->uuid.bytes, service->uuid.length);
    put(&json, ",\"uuid\":");
    put_uuid(&json, characteristic->uuid.bytes, characteristic->uuid.length);
    put(&json, ",\"name\":");
    put_name(&json, cap_ble_characteristic_name(characteristic->uuid.bytes, characteristic->uuid.length));
    put(&json, ",\"handle\":%u,\"properties\":[", (unsigned) characteristic->value_handle);
    for (size_t bit = 0, listed = 0; bit < 8; bit++) {
        if (characteristic->properties & (1u << bit)) put(&json, "%s\"%s\"", listed++ ? "," : "", PROPERTIES[bit]);
    }
    put(&json, "],\"subscribable\":%s,\"subscribed\":\"%s\"}", characteristic->configuration_handle ? "true" : "false",
        cap_ble_subscribe_name(characteristic->subscribed));
    return json_done(&json);
}

int32_t cap_ble_operation_json(const cap_ble_operation_t *operation, char *out, size_t room)
{
    if (!operation || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"operation\":%ld,\"kind\":\"%s\",\"state\":\"%s\",\"error\":\"%s\",\"att_error\":%u,"
               "\"att_error_name\":\"%s\",\"handle\":%u,\"elapsed_ms\":%lu,\"length\":%u,\"truncated\":%s,\"value\":",
        (long) operation->operation, cap_ble_operation_kind_name(operation->kind),
        cap_ble_operation_state_name(operation->state), operation->error ? cap_ble_error_name(operation->error) : "",
        (unsigned) operation->att_error, att_error_name(operation->att_error), (unsigned) operation->handle,
        (unsigned long) operation->elapsed_ms, (unsigned) operation->length, operation->truncated ? "true" : "false");
    bool read = operation->kind == CAP_BLE_OPERATION_READ && operation->state == CAP_BLE_OPERATION_DONE;
    if (read) put_hex(&json, operation->value, operation->length < CAP_BLE_VALUE_MAX ? operation->length : CAP_BLE_VALUE_MAX);
    else put(&json, "null");
    put(&json, "}");
    return json_done(&json);
}

int32_t cap_ble_notification_json(const cap_ble_notification_t *notification, char *out, size_t room)
{
    if (!notification || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"sequence\":%lu,\"handle\":%u,\"kind\":\"%s\",\"at_ms\":%lu,\"length\":%u,\"truncated\":%s,\"value\":",
        (unsigned long) notification->sequence, (unsigned) notification->handle,
        notification->indication ? "indicate" : "notify", (unsigned long) notification->at_ms,
        (unsigned) notification->length, notification->truncated ? "true" : "false");
    put_hex(&json, notification->value, notification->length < CAP_BLE_VALUE_MAX ? notification->length : CAP_BLE_VALUE_MAX);
    put(&json, "}");
    return json_done(&json);
}
