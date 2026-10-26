/* BLESCAN and BLECONN on the control channel; the lines and JSON are in docs/architecture/calling-capabilities.md, `ble`. @req PLG-109 @req PLG-110 */
#include "plug.h"
#include "cap_ble.h"
#include "cap_control.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OWNER "ble-agent"
#define READ_DEFAULT 8
#define READ_MAX 16   /* @@BLEDEV or @@BLENOTE lines one READ or NOTES prints; the rest wait for the next (`more`) */

static char s_line[CAP_BLE_DEVICE_JSON_MAX];   /* one answer at a time: verbs arrive on the console reader's task */

static const char *advice(int32_t code)
{
    switch (code) {
    case CAP_BLE_ERR_ARGUMENT: return "duration_ms is 1..30000, min_rssi -127..127, limit 1..16, since <= the head";
    case CAP_BLE_ERR_NO_RADIO: return "the BLE stack would not start on this panel; the log says why";
    case CAP_BLE_ERR_BUSY: return "a scan, a connection or an operation is live; read it, wait for its end, or stop it";
    case CAP_BLE_ERR_SCAN: return "not the latest scan: START a new one, or READ the id STATUS gives";
    case CAP_BLE_ERR_DENIED: return "another owner started this; wait for its end";
    case CAP_BLE_ERR_NO_MEMORY: return "no memory for the table";
    case CAP_BLE_ERR_STACK: return "the BLE stack refused; try again";
    case CAP_BLE_ERR_SIZE: return "an entry did not fit the answer line; read on from `next`";
    default: return "";
    }
}

/* The central role's refusals, apart from the scan's. */
static const char *link_advice(int32_t code)
{
    switch (code) {
    case CAP_BLE_ERR_ARGUMENT: return "grant <target>/<uuid>,.. (1..4 services), timeout_ms 1..10000, handle and hex as listed";
    case CAP_BLE_ERR_NOT_GRANTED: return "the address is outside the grant, or its scanned name does not match: scan, then OPEN";
    case CAP_BLE_ERR_NOT_FOUND: return "no device in the latest scan matches the name pattern: BLESCAN first";
    case CAP_BLE_ERR_AMBIGUOUS: return "more than one device matches: give the address after the grant";
    case CAP_BLE_ERR_CONNECTION: return "not the latest connection, or it ended: STATUS says why";
    case CAP_BLE_ERR_HANDLE: return "not a characteristic of a granted service: GATT lists the handles";
    case CAP_BLE_ERR_NOT_PERMITTED: return "its properties do not allow that (GATT lists them)";
    case CAP_BLE_ERR_TOO_LONG: return "longer than the link's MTU less 3, or 128 bytes";
    case CAP_BLE_ERR_NOT_READY: return "still connecting or discovering: STATUS until ready";
    default: return advice(code);
    }
}

static void refuse(const char *verb, int32_t code)
{
    printf("@@ERR %s %s: %s\n", verb, cap_ble_error_name(code), strcmp(verb, "BLECONN") ? advice(code) : link_advice(code));
}

/* `prefix` and the object `length` bytes of s_line hold, with `tail` (",\"next\":..") inside it when given. */
static void say_object(const char *verb, const char *prefix, int32_t length, const char *tail)
{
    if (length < 2) {
        refuse(verb, length);
        return;
    }
    s_line[length - 1] = '\0';   /* the closing brace, put back after the tail */
    printf("%s %s%s}\n", prefix, s_line, tail ? tail : "");
}

static void say_status(const char *tail)
{
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    say_object("BLESCAN", "@@BLESCAN", cap_ble_status_json(&status, s_line, sizeof s_line), tail);
}

static void start(long duration, long min_rssi, const char *mode_name)
{
    int32_t mode = cap_ble_scan_mode_parse(mode_name);
    if (mode < 0) {
        printf("@@ERR BLESCAN argument: mode is passive or active, not '%s'\n", mode_name);
        return;
    }
    if (duration < 1 || duration > (long) CAP_BLE_SCAN_MAX_MS || min_rssi < -127 || min_rssi > 127) {
        refuse("BLESCAN", CAP_BLE_ERR_ARGUMENT);
        return;
    }
    cap_ble_scan_request_t request = {(uint32_t) duration, (int8_t) min_rssi, (cap_ble_scan_mode_t) mode};
    int32_t scan = cap_ble_scan_start(&request, OWNER);
    if (scan < 0) refuse("BLESCAN", scan);
    else say_status(NULL);
}

static void read_changes(long scan, long since, long limit)
{
    if (since < 0 || limit < 1 || limit > READ_MAX) {
        refuse("BLESCAN", CAP_BLE_ERR_ARGUMENT);
        return;
    }
    uint32_t cursor = (uint32_t) since;
    for (long index = 0; index < limit; index++) {
        cap_ble_device_t device;
        int32_t read = cap_ble_scan_read((int32_t) scan, cursor, &device, 1, &cursor);
        if (read < 0) {
            refuse("BLESCAN", read);
            return;
        }
        if (read == 0) break;
        int32_t written = cap_ble_device_json(&device, s_line, sizeof s_line);
        if (written < 0) refuse("BLESCAN", written);   /* never silently: CAP_BLE_DEVICE_JSON_MAX is sized to the largest */
        else printf("@@BLEDEV %s\n", s_line);
    }
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    char tail[48];
    snprintf(tail, sizeof tail, ",\"next\":%lu,\"more\":%s", (unsigned long) cursor,
             status.scan == scan && status.head > cursor ? "true" : "false");
    say_status(tail);
}

static bool handle_scan(const char *line)
{
    long first = 0, second = 0, third = 0;
    char mode[16] = "passive";
    int count;
    if ((count = sscanf(line, "BLESCAN START %ld %ld %15s", &first, &second, mode)) >= 1) {
        if (count == 1) sscanf(line, "BLESCAN START %ld %15s", &first, mode);   /* a mode without min_rssi */
        start(first, count >= 2 ? second : -127, mode);
    } else if ((count = sscanf(line, "BLESCAN READ %ld %ld %ld", &first, &second, &third)) >= 1) {
        read_changes(first, count >= 2 ? second : 0, count == 3 ? third : READ_DEFAULT);
    } else if (sscanf(line, "BLESCAN STOP %ld", &first) == 1) {
        int32_t stopped = cap_ble_scan_stop((int32_t) first, OWNER);
        if (stopped < 0) refuse("BLESCAN", stopped);
        else say_status(NULL);
    } else if (!strcmp(line, "BLESCAN STATUS")) {
        say_status(NULL);
    } else {
        printf("@@ERR BLESCAN usage: START <duration_ms> [min_rssi] [passive|active] | READ <scan> [since] [limit] | STOP <scan> | STATUS\n");
    }
    return true;
}

/* ---------------------------------------------------------------------------------------- BLECONN -- */

static void say_link(const char *tail)
{
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    say_object("BLECONN", "@@BLECONN", cap_ble_link_json(&status, s_line, sizeof s_line), tail);
}

static void say_operation(long connection, int32_t operation)
{
    cap_ble_operation_t result;
    int32_t found = operation < 0 ? operation : cap_ble_operation_result((int32_t) connection, operation, &result);
    if (found < 0) refuse("BLECONN", found);
    else say_object("BLECONN", "@@BLEOP", cap_ble_operation_json(&result, s_line, sizeof s_line), NULL);
}

/* "a4:c1:38:01:02:03" into six bytes, most significant first; false if it is not one. */
static bool address_of(const char *text, uint8_t out[6])
{
    unsigned bytes[6];
    char end;
    if (sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x%c", &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5], &end) != 6)
        return false;
    for (size_t index = 0; index < 6; index++) out[index] = (uint8_t) bytes[index];
    return true;
}

static void open_link(const char *arguments)
{
    char text[CAP_BLE_GRANT_TEXT_MAX + 1] = "", second[24] = "";
    long timeout = CAP_BLE_CONNECT_DEFAULT_MS;
    int count = sscanf(arguments, "%192s %23s %ld", text, second, &timeout);
    uint8_t address[6];
    bool addressed = count >= 2 && address_of(second, address);
    if (count == 2 && !addressed) timeout = strtol(second, NULL, 10);   /* OPEN <grant> <timeout_ms> */
    cap_ble_grant_t grant;
    int32_t refused = count < 1 || timeout < 1 || timeout > (long) CAP_BLE_CONNECT_MAX_MS ||
                      (count == 3 && !addressed) ? CAP_BLE_ERR_ARGUMENT : cap_ble_grant_parse(text, OWNER, &grant);
    int32_t connection = refused ? refused : cap_ble_connect(&grant, addressed ? address : NULL, (uint32_t) timeout);
    if (connection < 0) refuse("BLECONN", connection);
    else say_link(NULL);
}

/* @@BLESVC per service, @@BLECHR per characteristic, then the status; one entry on the stack at a time. */
static void list_gatt(long connection)
{
    cap_ble_service_t service;
    int32_t read = cap_ble_services_read((int32_t) connection, 0, &service, 1);
    if (read < 0) {
        refuse("BLECONN", read);
        return;
    }
    for (size_t index = 0; cap_ble_services_read((int32_t) connection, index, &service, 1) == 1; index++)
        say_object("BLECONN", "@@BLESVC", cap_ble_service_json(&service, s_line, sizeof s_line), NULL);
    cap_ble_characteristic_t characteristic;
    for (size_t index = 0; cap_ble_characteristics_read((int32_t) connection, index, &characteristic, 1) == 1; index++) {
        cap_ble_services_read((int32_t) connection, characteristic.service, &service, 1);
        say_object("BLECONN", "@@BLECHR",
                   cap_ble_characteristic_json(&characteristic, &service, s_line, sizeof s_line), NULL);
    }
    say_link(NULL);
}

static int nibble(char digit)
{
    const char *at = digit ? strchr("0123456789abcdef0123456789ABCDEF", digit) : NULL;
    return at ? (int) ((at - "0123456789abcdef0123456789ABCDEF") % 16) : -1;
}

/* `hex` (two digits a byte) into `out`; the byte count, or -1. */
static long bytes_of(const char *hex, uint8_t *out, size_t room)
{
    size_t digits = strlen(hex);
    if (digits % 2 || digits / 2 > room) return -1;
    for (size_t index = 0; index < digits / 2; index++) {
        int high = nibble(hex[2 * index]), low = nibble(hex[2 * index + 1]);
        if (high < 0 || low < 0) return -1;
        out[index] = (uint8_t) (high << 4 | low);
    }
    return (long) (digits / 2);
}

static void write_value(const char *arguments)
{
    long connection = 0, handle = 0;
    char hex[2 * CAP_BLE_VALUE_MAX + 2] = "", mode[16] = "";
    uint8_t value[CAP_BLE_VALUE_MAX];
    int count = sscanf(arguments, "%ld %ld %257s %15s", &connection, &handle, hex, mode);
    long length = count >= 3 ? bytes_of(hex, value, sizeof value) : -1;
    bool response = count < 4 || strcmp(mode, "noresponse");
    if (length < 0 || handle < 1 || handle > 0xFFFF || (count == 4 && response)) {
        refuse("BLECONN", length < 0 && strlen(hex) > 2 * CAP_BLE_VALUE_MAX ? CAP_BLE_ERR_TOO_LONG : CAP_BLE_ERR_ARGUMENT);
        return;
    }
    say_operation(connection, cap_ble_value_write((int32_t) connection, (uint16_t) handle, value, (size_t) length,
                                                  response, OWNER));
}

static void subscribe(const char *arguments)
{
    long connection = 0, handle = 0;
    char mode[16] = "";
    static const char *const MODES[] = {"off", "notify", "indicate"};
    int found = -1;
    if (sscanf(arguments, "%ld %ld %15s", &connection, &handle, mode) == 3) {
        for (int index = 0; index < 3; index++) found = strcmp(mode, MODES[index]) ? found : index;
    }
    if (found < 0 || handle < 1 || handle > 0xFFFF) {
        refuse("BLECONN", CAP_BLE_ERR_ARGUMENT);
        return;
    }
    say_operation(connection, cap_ble_subscribe((int32_t) connection, (uint16_t) handle, (cap_ble_subscribe_t) found, OWNER));
}

static void read_notes(long connection, long since, long limit)
{
    if (since < 0 || limit < 1 || limit > READ_MAX) {
        refuse("BLECONN", CAP_BLE_ERR_ARGUMENT);
        return;
    }
    uint32_t cursor = (uint32_t) since, skipped = 0, gap = 0;
    for (long index = 0; index < limit; index++) {
        cap_ble_notification_t notification;
        int32_t read = cap_ble_notifications_read((int32_t) connection, cursor, &notification, 1, &cursor, &gap);
        if (read < 0) {
            refuse("BLECONN", read);
            return;
        }
        skipped += gap;
        if (read == 0) break;
        say_object("BLECONN", "@@BLENOTE", cap_ble_notification_json(&notification, s_line, sizeof s_line), NULL);
    }
    cap_ble_link_status_t status;
    cap_ble_link_status(&status);
    char tail[72];
    snprintf(tail, sizeof tail, ",\"next\":%lu,\"more\":%s,\"skipped\":%lu", (unsigned long) cursor,
             status.connection == connection && status.head > cursor ? "true" : "false", (unsigned long) skipped);
    say_link(tail);
}

static bool handle_link(const char *line)
{
    long first = 0, second = 0, third = 0;
    int count;
    if (!strncmp(line, "BLECONN OPEN ", 13)) {
        open_link(line + 13);
    } else if (sscanf(line, "BLECONN GATT %ld", &first) == 1) {
        list_gatt(first);
    } else if (sscanf(line, "BLECONN READ %ld %ld", &first, &second) == 2) {
        say_operation(first, second < 1 || second > 0xFFFF ? CAP_BLE_ERR_ARGUMENT
                                                           : cap_ble_value_read((int32_t) first, (uint16_t) second, OWNER));
    } else if (!strncmp(line, "BLECONN WRITE ", 14)) {
        write_value(line + 14);
    } else if (!strncmp(line, "BLECONN SUBSCRIBE ", 18)) {
        subscribe(line + 18);
    } else if (sscanf(line, "BLECONN OP %ld %ld", &first, &second) == 2) {
        say_operation(first, (int32_t) second);
    } else if ((count = sscanf(line, "BLECONN NOTES %ld %ld %ld", &first, &second, &third)) >= 1) {
        read_notes(first, count >= 2 ? second : 0, count == 3 ? third : READ_DEFAULT);
    } else if (sscanf(line, "BLECONN CLOSE %ld", &first) == 1) {
        int32_t closed = cap_ble_disconnect((int32_t) first, OWNER);
        if (closed < 0) refuse("BLECONN", closed);
        else say_link(NULL);
    } else if (!strcmp(line, "BLECONN STATUS")) {
        say_link(NULL);
    } else {
        printf("@@ERR BLECONN usage: OPEN <grant> [address] [timeout_ms] | GATT <c> | READ <c> <handle> | WRITE <c> "
               "<handle> <hex> [noresponse] | SUBSCRIBE <c> <handle> notify|indicate|off | OP <c> <op> | NOTES <c> "
               "[since] [limit] | CLOSE <c> | STATUS\n");
    }
    return true;
}

static bool handle(const char *line)
{
    if (!strncmp(line, "BLESCAN", 7) && (!line[7] || line[7] == ' ')) return handle_scan(line);
    if (!strncmp(line, "BLECONN", 7) && (!line[7] || line[7] == ' ')) return handle_link(line);
    return false;
}

static esp_err_t init(void)
{
    return cap_control_register("BLESCAN", handle) && cap_control_register("BLECONN", handle) ? ESP_OK
                                                                                               : ESP_ERR_INVALID_STATE;
}

/* A stopped agent's scan and connection end with it. */
static void stop(void) { cap_ble_release_owner(OWNER); }

const plug_api_t ble_agent_api = {
    .init = init,
    .stop = stop,
};
