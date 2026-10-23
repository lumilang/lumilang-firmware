/* BLESCAN on the control channel: the `ble` capability's passive scan, for an agent driving the panel (panel_ctrl
 * today, the planned panel_ble_scan_* MCP tools next). Each answer is one JSON object per line; the shapes are
 * cap_ble_device_json()'s and cap_ble_status_json()'s (docs/architecture/calling-capabilities.md, `ble`).
 *
 *     BLESCAN START <duration_ms> [min_rssi]   ->  @@BLESCAN {status}
 *     BLESCAN READ <scan> [since] [limit]      ->  @@BLEDEV {device} per change, then @@BLESCAN {status,next,more}
 *     BLESCAN STOP <scan>                      ->  @@BLESCAN {status}
 *     BLESCAN STATUS                           ->  @@BLESCAN {status}
 *
 * A refusal is `@@ERR BLESCAN <code name>: <what to do>`. @req PLG-109 */
#include "plug.h"
#include "cap_ble.h"
#include "cap_control.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OWNER "ble-agent"
#define READ_DEFAULT 8
#define READ_MAX 16   /* @@BLEDEV lines one READ prints; the rest wait for the next READ (`more`) */

static char s_line[CAP_BLE_DEVICE_JSON_MAX];   /* one answer at a time: verbs arrive on the console reader's task */

static const char *advice(int32_t code)
{
    switch (code) {
    case CAP_BLE_ERR_ARGUMENT: return "duration_ms is 1..30000, min_rssi -127..127, limit 1..16, since <= the head";
    case CAP_BLE_ERR_NO_RADIO: return "the BLE stack would not start on this panel; the log says why";
    case CAP_BLE_ERR_BUSY: return "a scan runs; READ it, wait for its end (remaining_ms), or STOP it";
    case CAP_BLE_ERR_SCAN: return "not the latest scan: START a new one, or READ the id STATUS gives";
    case CAP_BLE_ERR_DENIED: return "another owner started this scan; wait for its end";
    case CAP_BLE_ERR_NO_MEMORY: return "no memory for the device table";
    case CAP_BLE_ERR_STACK: return "the BLE stack refused to begin discovery; START again";
    case CAP_BLE_ERR_SIZE: return "a device did not fit the answer line; READ on from `next`";
    default: return "";
    }
}

static void refuse(int32_t code)
{
    printf("@@ERR BLESCAN %s: %s\n", cap_ble_error_name(code), advice(code));
}

/* @@BLESCAN with the status, and `tail` (",\"next\":..") inside the object when given. */
static void say_status(const char *tail)
{
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    int32_t length = cap_ble_status_json(&status, s_line, sizeof s_line);
    if (length < 2) {
        refuse(length);
        return;
    }
    s_line[length - 1] = '\0';   /* the closing brace, put back after the tail */
    printf("@@BLESCAN %s%s}\n", s_line, tail ? tail : "");
}

static void start(long duration, long min_rssi)
{
    if (duration < 1 || duration > (long) CAP_BLE_SCAN_MAX_MS || min_rssi < -127 || min_rssi > 127) {
        refuse(CAP_BLE_ERR_ARGUMENT);
        return;
    }
    cap_ble_scan_request_t request = {(uint32_t) duration, (int8_t) min_rssi};
    int32_t scan = cap_ble_scan_start(&request, OWNER);
    if (scan < 0) refuse(scan);
    else say_status(NULL);
}

static void read_changes(long scan, long since, long limit)
{
    if (since < 0 || limit < 1 || limit > READ_MAX) {
        refuse(CAP_BLE_ERR_ARGUMENT);
        return;
    }
    uint32_t cursor = (uint32_t) since;
    for (long index = 0; index < limit; index++) {
        cap_ble_device_t device;
        int32_t read = cap_ble_scan_read((int32_t) scan, cursor, &device, 1, &cursor);
        if (read < 0) {
            refuse(read);
            return;
        }
        if (read == 0) break;
        int32_t written = cap_ble_device_json(&device, s_line, sizeof s_line);
        if (written < 0) refuse(written);   /* never silently: CAP_BLE_DEVICE_JSON_MAX is sized to the largest */
        else printf("@@BLEDEV %s\n", s_line);
    }
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    char tail[48];
    snprintf(tail, sizeof tail, ",\"next\":%lu,\"more\":%s", (unsigned long) cursor,
             status.scan == scan && status.head > cursor ? "true" : "false");
    say_status(tail);
}

static bool handle(const char *line)
{
    long first = 0, second = 0, third = 0;
    int count;
    if ((count = sscanf(line, "BLESCAN START %ld %ld", &first, &second)) >= 1) {
        start(first, count == 2 ? second : -127);
    } else if ((count = sscanf(line, "BLESCAN READ %ld %ld %ld", &first, &second, &third)) >= 1) {
        read_changes(first, count >= 2 ? second : 0, count == 3 ? third : READ_DEFAULT);
    } else if (sscanf(line, "BLESCAN STOP %ld", &first) == 1) {
        int32_t stopped = cap_ble_scan_stop((int32_t) first, OWNER);
        if (stopped < 0) refuse(stopped);
        else say_status(NULL);
    } else if (!strcmp(line, "BLESCAN STATUS")) {
        say_status(NULL);
    } else if (!strncmp(line, "BLESCAN", 7)) {
        printf("@@ERR BLESCAN usage: START <duration_ms> [min_rssi] | READ <scan> [since] [limit] | STOP <scan> | STATUS\n");
    } else {
        return false;
    }
    return true;
}

static esp_err_t init(void) { return cap_control_register("BLESCAN", handle) ? ESP_OK : ESP_ERR_INVALID_STATE; }

/* A stopped agent's scan ends with it. */
static void stop(void) { cap_ble_release_owner(OWNER); }

const plug_api_t ble_agent_api = {
    .init = init,
    .stop = stop,
};
