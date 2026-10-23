/* The `ble` capability's logic, platform-free: the scan's lifetime and deadlines, the device table, the cursor, and
 * what an advertisement says. ble_backend_nimble.c is the radio. @req PLG-109 */
#include "cap_ble.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ble_backend.h"

#define OVERRUN_GRACE_MS 1000u   /* past its duration, a scan the stack has not ended is cancelled */
#define RSSI_UNKNOWN 127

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

/* settle() and the cancel it asks for, the cancel outside the lock as the backend requires. */
static void settle_now(void)
{
    table_lock();
    bool cancel = settle(cap_ble_platform()->now_ms());
    table_unlock();
    if (cancel) cap_ble_platform()->stop();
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
    if (!live() && !s_allocating && s_devices) return 0;
    return s_devices || s_allocating ? CAP_BLE_ERR_BUSY : CAP_BLE_ERR_NO_MEMORY;
}

int32_t cap_ble_scan_start(const cap_ble_scan_request_t *request, const char *owner)
{
    const cap_ble_backend_t *backend = cap_ble_platform();
    if (!request || !owner_valid(owner) || request->duration_ms == 0 || request->duration_ms > CAP_BLE_SCAN_MAX_MS)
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
    s_scan.requested_ms = backend->now_ms();
    table_unlock();

    int32_t started = backend->start(request->duration_ms);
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

size_t cap_ble_release_owner(const char *owner)
{
    if (!owner_valid(owner)) return 0;
    table_lock();
    bool cancel = live() && !strncmp(owner, s_scan.owner, CAP_BLE_OWNER_BYTES);
    if (cancel) finish(CAP_BLE_END_STOPPED, 0, cap_ble_platform()->now_ms());
    table_unlock();
    if (cancel) cap_ble_platform()->stop();
    return cancel;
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

/* A kept device updated from `report`; true when it changed (new advertisement bytes or a new name). */
static bool update_device(cap_ble_device_t *device, const cap_ble_report_t *report, cap_ble_span_t name,
                          bool complete, uint32_t seen_ms)
{
    bool changed = false;
    device->rssi = report->rssi;
    device->reports++;
    device->last_seen_ms = seen_ms;
    if (report->event_type <= 3) device->connectable = report->event_type <= 1;
    if (device->advert_length != report->length || memcmp(device->advert, report->data, report->length)) {
        memcpy(device->advert, report->data, report->length);
        device->advert_length = report->length;
        changed = true;
    }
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

/* Bluetooth SIG Assigned Numbers, 16-bit UUIDs: GATT services, and a few member services a home is full of. */
static const struct {
    uint16_t uuid;
    const char *name;
} SERVICE_NAMES[] = {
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

/* @cost O(table) per lookup; the table is 63 entries */
const char *cap_ble_service_name(const uint8_t *uuid, size_t length)
{
    if (!uuid) return NULL;
    bool short_form = length == 2 || (length == 4 && !uuid[2] && !uuid[3]) ||
                      (length == 16 && !memcmp(uuid, BASE_UUID, 12) && !uuid[14] && !uuid[15]);
    if (!short_form) return NULL;
    const uint8_t *low = length == 16 ? uuid + 12 : uuid;
    uint16_t value = (uint16_t) (low[0] | low[1] << 8);
    for (size_t index = 0; index < sizeof SERVICE_NAMES / sizeof SERVICE_NAMES[0]; index++) {
        if (SERVICE_NAMES[index].uuid == value) return SERVICE_NAMES[index].name;
    }
    return NULL;
}

const char *cap_ble_address_kind(const cap_ble_device_t *device)
{
    static const char *const RANDOM_KINDS[] = {"random-non-resolvable", "random-resolvable", "random-reserved",
                                               "random-static"};
    if (!device) return "";
    return device->address_type == CAP_BLE_ADDRESS_PUBLIC ? "public" : RANDOM_KINDS[device->address[0] >> 6];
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

const char *cap_ble_error_name(int32_t code)
{
    static const char *const names[] = {"argument", "no-radio", "busy", "scan", "denied", "no-memory", "stack", "size"};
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
    put(&json, "}");
    return json.used < room ? (int32_t) json.used : CAP_BLE_ERR_SIZE;
}

int32_t cap_ble_status_json(const cap_ble_scan_status_t *status, char *out, size_t room)
{
    if (!status || !out || !room) return CAP_BLE_ERR_ARGUMENT;
    json_t json = {out, room, 0};
    put(&json, "{\"scan\":%ld,\"state\":\"%s\",\"end\":\"%s\",\"stack_code\":%ld,\"duration_ms\":%lu,"
               "\"elapsed_ms\":%lu,\"remaining_ms\":%lu,\"min_rssi\":%d,\"device_count\":%lu,\"reports\":%lu,"
               "\"reports_dropped\":%lu,\"reports_weak\":%lu,\"head\":%lu}",
        (long) status->scan, cap_ble_state_name(status->state), cap_ble_end_name(status->end),
        (long) status->stack_code, (unsigned long) status->duration_ms, (unsigned long) status->elapsed_ms,
        (unsigned long) status->remaining_ms, status->min_rssi, (unsigned long) status->devices,
        (unsigned long) status->reports, (unsigned long) status->reports_dropped, (unsigned long) status->reports_weak,
        (unsigned long) status->head);
    return json.used < room ? (int32_t) json.used : CAP_BLE_ERR_SIZE;
}
