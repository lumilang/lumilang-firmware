/* @req PLG-109 @req PLG-110
 *
 * BLESCAN and BLECONN as an agent drives them: lines in through the real cap_control, a scan and a connection on the
 * real cap_ble over the mock radio and GATT server, JSON lines out. Every answer is one object an agent can parse;
 * every refusal names its code and the fix.
 *
 *     python3 plugin/host/harness.py test ble-agent
 */
#include <stdlib.h>
#include <string.h>

#include "cap_ble.h"
#include "fakes.h"
#include "hostplug.h"

extern const plug_api_t ble_agent_api;

static char *s_said, *s_before;   /* a check's message may read s_said before its feed() runs: kept one call longer */

/* `line` fed to the channel, and everything the plugin printed for it kept in s_said. */
static bool feed(const char *line)
{
    free(s_before);
    s_before = s_said;
    hp_capture();
    bool claimed = fake_control_feed(line);
    s_said = hp_uncapture();
    return claimed;
}

static bool said(const char *needle) { return s_said && strstr(s_said, needle); }

static int lines_starting(const char *prefix)
{
    int count = 0;
    for (const char *at = s_said; at && (at = strstr(at, prefix)); at += strlen(prefix)) count++;
    return count;
}

static void refusals(void)
{
    hp_check(feed("BLESCAN STATUS") && said("@@BLESCAN {\"scan\":0,\"state\":\"idle\""),
             "before any scan, STATUS answers scan 0, idle (%s)", s_said);
    hp_check(feed("BLESCAN START 0") && said("@@ERR BLESCAN argument: duration_ms is 1..30000"),
             "a zero duration is refused by code name, with the range");
    hp_check(feed("BLESCAN START 40000") && said("@@ERR BLESCAN argument"), "so is one over 30 s");
    hp_check(feed("BLESCAN START 1000 -90 loud") &&
                 said("@@ERR BLESCAN argument: mode is passive or active, not 'loud'") && feed("BLESCAN START 1000 Active") && said("not 'Active'") && fake_ble_starts() == 0,
             "an unknown mode is refused by name, with or without min_rssi, before the radio");
    hp_check(feed("BLESCAN") && said("@@ERR BLESCAN usage: START"), "a bare verb answers its usage");
    hp_check(!feed("BLESCANNER"), "a longer word is not claimed");
}

static void a_scan_starts(void)
{
    hp_check(feed("BLESCAN START 5000 -90") && said("\"scan\":1,\"state\":\"running\"") &&
                 said("\"duration_ms\":5000") && said("\"min_rssi\":-90,\"mode\":\"passive\"") &&
                 !fake_ble_last_active(),
             "START answers the running scan, its duration and floor, passive unless asked (%s)", s_said);
    hp_check(feed("BLESCAN START 1000") && said("@@ERR BLESCAN busy: a scan, a connection or an operation is live"),
             "a second START is BUSY");
    static const uint8_t PLUG[6] = {0xc4, 0x7c, 0x8d, 0x6a, 0x1b, 0x22};
    static const uint8_t ADVERT[] = {0x02, 0x01, 0x06, 0x03, 0x03, 0x0f, 0x18, 0x05, 0x09, 'P', 'l', 'u', 'g'};
    fake_ble_hear(PLUG, CAP_BLE_ADDRESS_PUBLIC, 0, -55, ADVERT, sizeof ADVERT);
}

static void a_scan_read_by_cursor(void)
{
    static const uint8_t ADVERT[] = {0x02, 0x01, 0x06};
    for (uint8_t index = 0; index < 3; index++) {
        uint8_t other[6] = {0x10, 0, 0, 0, 0, index};
        fake_ble_hear(other, CAP_BLE_ADDRESS_PUBLIC, 3, -70, ADVERT, sizeof ADVERT);
    }
    hp_check(feed("BLESCAN READ 1 0 2") && lines_starting("@@BLEDEV ") == 2 &&
                 said("\"address\":\"c4:7c:8d:6a:1b:22\"") && said("{\"uuid\":\"180f\",\"name\":\"Battery\"}") &&
                 said("\"next\":2,\"more\":true"),
             "READ with a limit of 2: two device lines, oldest first, and `more` (%s)", s_said);
    hp_check(feed("BLESCAN READ 1 2") && lines_starting("@@BLEDEV ") == 2 && said("\"next\":4,\"more\":false"),
             "the next READ from its cursor has the rest, and no more");
    hp_check(feed("BLESCAN READ 1 4") && lines_starting("@@BLEDEV ") == 0 && said("\"next\":4,\"more\":false"),
             "caught up: no device lines, the cursor where it was");
    hp_check(feed("BLESCAN READ 1 9") && said("@@ERR BLESCAN argument"), "a cursor past the head is refused");
    hp_check(feed("BLESCAN READ 2") && said("@@ERR BLESCAN scan: not the latest scan"), "so is an unknown scan");
    hp_check(feed("BLESCAN READ 1 0 17") && said("@@ERR BLESCAN argument"), "and a limit over 16");
}

static void endings(void)
{
    hp_check(feed("BLESCAN STOP 1") && said("\"state\":\"ended\",\"end\":\"stopped\"") && fake_ble_stops() == 1,
             "STOP ends it, the radio told, the end `stopped` (%s)", s_said);
    hp_check(feed("BLESCAN READ 1") && lines_starting("@@BLEDEV ") == 4, "an ended scan's devices stay readable");

    hp_check(feed("BLESCAN START 2000 active") && said("\"scan\":2") && said("\"mode\":\"active\"") &&
                 fake_ble_last_active(),
             "a new scan after the end, active when asked");
    ble_agent_api.stop();
    hp_check(feed("BLESCAN STATUS") && said("\"end\":\"stopped\""), "the agent stopping stops its scan");
    fake_ble_start_answers(CAP_BLE_ERR_NO_RADIO, true);
    hp_check(feed("BLESCAN START 2000") && said("@@ERR BLESCAN no-radio: the BLE stack would not start"),
             "a radio that will not start is said so");
    hp_check(feed("BLESCAN STATUS") && said("\"end\":\"no-start\",\"stack_code\":-2"),
             "and the status names the scan that never began");
}

/* A sensor with Environmental Sensing (temperature notifies at handle 8) and a vendor characteristic at 11, heard
 * as "ATC_1234". */
static void a_sensor_nearby(void)
{
    static const uint8_t ENVIRONMENT[2] = {0x1a, 0x18}, TEMPERATURE[2] = {0x6e, 0x2a}, VENDOR[2] = {0x01, 0xff};
    static const uint8_t VALUE[2] = {0x34, 0x08}, ADDRESS[6] = {0xe1, 0x22, 0x33, 0x44, 0x55, 0x66};
    static const uint8_t ADVERT[] = {0x02, 0x01, 0x06, 0x09, 0x09, 'A', 'T', 'C', '_', '1', '2', '3', '4'};
    fake_ble_reset();
    fake_ble_gatt_service(ENVIRONMENT, 2, 6, 12);
    fake_ble_gatt_characteristic(TEMPERATURE, 2, 8, CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY, 9, VALUE, 2);
    fake_ble_gatt_characteristic(VENDOR, 2, 11, CAP_BLE_PROPERTY_WRITE | CAP_BLE_PROPERTY_WRITE_NO_RESPONSE, 0, NULL, 0);
    feed("BLESCAN START 1000");
    fake_ble_hear(ADDRESS, CAP_BLE_ADDRESS_RANDOM, 0, -50, ADVERT, sizeof ADVERT);
    cap_ble_scan_status_t status;
    cap_ble_scan_status(&status);
    cap_ble_scan_stop(status.scan, "ble-agent");
}

static void a_connection(void)
{
    a_sensor_nearby();
    hp_check(feed("BLECONN OPEN Kitchen*/181a") && said("@@ERR BLECONN not-found: no device in the latest scan matches"),
             "a pattern nothing in the scan matches is not-found, with what to do (%s)", s_said);
    hp_check(feed("BLECONN OPEN ATC_*/181a 11:22:33:44:55:66") && said("@@ERR BLECONN not-granted"),
             "an address the grant does not cover is not-granted");
    hp_check(feed("BLECONN OPEN ATC_*") && said("@@ERR BLECONN argument: grant <target>/<uuid>"), "a grant with no services");
    hp_check(feed("BLECONN OPEN ATC_*/181a 4000") &&
                 said("@@BLECONN {\"connection\":1,\"state\":\"ready\",\"end\":\"\",\"stack_code\":0,"
                      "\"address\":\"e1:22:33:44:55:66\",\"address_type\":\"random-static\""),
             "OPEN connects and answers the status, ready (%s)", s_said);
}

/* On connection 1, which a_connection() opened. */
static void connection_operations(void)
{
    hp_check(feed("BLECONN GATT 1") && lines_starting("@@BLESVC ") == 1 && lines_starting("@@BLECHR ") == 2 &&
                 said("\"name\":\"Temperature\",\"handle\":8,\"properties\":[\"read\",\"notify\"]") &&
                 said("\"properties\":[\"write-no-response\",\"write\"],\"subscribable\":false"),
             "GATT lists the service and its characteristics, named, with handles and properties (%s)", s_said);
    hp_check(feed("BLECONN READ 1 8") && said("@@BLEOP {\"operation\":1,\"kind\":\"read\",\"state\":\"done\"") &&
                 said("\"length\":2,\"truncated\":false,\"value\":\"3408\"}"),
             "READ answers the operation, done, its value in hex (%s)", s_said);
    hp_check(feed("BLECONN WRITE 1 11 a0ff noresponse") && said("\"kind\":\"write\",\"state\":\"done\""),
             "WRITE without response is done at once");
    hp_check(feed("BLECONN WRITE 1 11 a0f") && said("@@ERR BLECONN argument"), "odd hex is refused");
    hp_check(feed("BLECONN WRITE 1 8 00") && said("@@ERR BLECONN not-permitted"), "a write the characteristic forbids");
}

static void connection_notifications(void)
{
    hp_check(feed("BLECONN SUBSCRIBE 1 8 notify") && said("\"kind\":\"subscribe\",\"state\":\"done\""),
             "SUBSCRIBE notify is done once the descriptor is written");
    for (uint8_t value = 0; value < 3; value++) fake_ble_notify(8, &value, 1, false);
    hp_check(feed("BLECONN NOTES 1 0 2") && lines_starting("@@BLENOTE ") == 2 &&
                 said("\"next\":2,\"more\":true,\"skipped\":0}"),
             "NOTES pages the notifications by cursor (%s)", s_said);
    hp_check(feed("BLECONN NOTES 1 2") && lines_starting("@@BLENOTE ") == 1 && said("\"next\":3,\"more\":false"),
             "and the rest from the cursor");
    hp_check(feed("BLECONN READ 1 3") && said("@@ERR BLECONN handle: not a characteristic of a granted service"),
             "a handle outside the granted services");
    hp_check(feed("BLECONN OP 1 2") && said("@@ERR BLECONN argument"), "only the latest operation is kept");
}

static void connection_ends(void)
{
    fake_ble_link_down(0x08);
    hp_check(feed("BLECONN STATUS") && said("\"state\":\"ended\",\"end\":\"link-lost\",\"stack_code\":8"),
             "a lost link is said by name (%s)", s_said);
    hp_check(feed("BLECONN READ 1 8") && said("@@ERR BLECONN connection: not the latest connection, or it ended"),
             "an ended connection is refused with what to do");
    a_sensor_nearby();
    hp_check(feed("BLECONN OPEN e1:22:33:44:55:66/181a") && said("\"connection\":2,\"state\":\"ready\""),
             "an address grant connects without a scan's name");
    hp_check(feed("BLESCAN START 1000") && said("@@ERR BLESCAN busy"), "no scan beside a connection");
    ble_agent_api.stop();
    hp_check(feed("BLECONN STATUS") && said("\"end\":\"requested\""), "the agent stopping closes its connection");
    hp_check(feed("BLECONN") && said("@@ERR BLECONN usage: OPEN <grant>"), "a bare BLECONN answers its usage");
    hp_check(!feed("BLECONNECT"), "a longer word is not claimed");
}

int main(void)
{
    hp_boot();
    refusals();
    a_scan_starts();
    a_scan_read_by_cursor();
    endings();
    a_connection();
    connection_operations();
    connection_notifications();
    connection_ends();
    free(s_said);
    free(s_before);
    return hp_done("ble-agent");
}
