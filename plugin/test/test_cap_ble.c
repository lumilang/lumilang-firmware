/* @req PLG-109
 *
 * cap_ble.c, unchanged, over the mock radio in fake_cap_ble.c: a scan always ends and says why, the table keeps
 * what it can and counts what it cannot, the cursor hands each change over once, and an advertisement is read
 * where the specification defines it and kept whole where it does not.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ble test_cap_ble.c ../caps/cap_ble/cap_ble.c \
 *        ../host/fakes/fake_cap_ble.c -I../caps/cap_ble/include -I../host/fakes -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_ble.h"
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static const uint8_t SENSOR[6] = {0xa4, 0xc1, 0x38, 0x01, 0x02, 0x03};
static const uint8_t PHONE[6] = {0x5d, 0x11, 0x22, 0x33, 0x44, 0x55};   /* top bits 01: a resolvable private address */

/* Flags, a complete 16-bit list (Environmental Sensing, an unnamed one), the complete name, BTHome service data. */
static const uint8_t THERMOMETER[] = {0x02, 0x01, 0x06, 0x05, 0x03, 0x1a, 0x18, 0x34, 0x12, 0x05, 0x09, 'A', 'T',
                                      'C', '1', 0x06, 0x16, 0xd2, 0xfc, 0x40, 0x02, 0xc4};

static cap_ble_scan_status_t status(void)
{
    cap_ble_scan_status_t out;
    cap_ble_scan_status(&out);
    return out;
}

static int32_t start(uint32_t duration_ms, int8_t min_rssi, const char *owner)
{
    cap_ble_scan_request_t request = {duration_ms, min_rssi};
    return cap_ble_scan_start(&request, owner);
}

/* Any scan still live, ended, so the next case starts from a known state. */
static void end_any(void)
{
    cap_ble_scan_status_t now = status();
    if (now.state == CAP_BLE_STATE_STARTING || now.state == CAP_BLE_STATE_RUNNING) fake_ble_end(0);
    fake_ble_reset();
}

static void refusals(void)
{
    ok(start(0, -127, "scanner") == CAP_BLE_ERR_ARGUMENT, "a zero duration is refused");
    ok(start(CAP_BLE_SCAN_MAX_MS + 1, -127, "scanner") == CAP_BLE_ERR_ARGUMENT, "a duration over the bound is refused");
    ok(start(1000, -127, NULL) == CAP_BLE_ERR_ARGUMENT && start(1000, -127, "") == CAP_BLE_ERR_ARGUMENT,
       "no owner is refused");
    char long_owner[CAP_BLE_OWNER_BYTES + 1];
    memset(long_owner, 'x', CAP_BLE_OWNER_BYTES);
    long_owner[CAP_BLE_OWNER_BYTES] = '\0';
    ok(start(1000, -127, long_owner) == CAP_BLE_ERR_ARGUMENT, "an owner over 31 bytes is refused");
    ok(cap_ble_scan_start(NULL, "scanner") == CAP_BLE_ERR_ARGUMENT, "no request is refused");
    ok(status().state == CAP_BLE_STATE_IDLE && status().scan == 0, "before any scan the status is idle, scan 0");
    uint32_t next;
    ok(cap_ble_scan_read(0, 0, NULL, 0, &next) == CAP_BLE_ERR_SCAN, "reading scan 0 is SCAN");
    ok(cap_ble_scan_stop(1, "scanner") == CAP_BLE_ERR_SCAN, "stopping a scan never started is SCAN");
    fake_ble_allocation_fails(true);
    ok(start(1000, -127, "scanner") == CAP_BLE_ERR_NO_MEMORY, "no room for the table is NO_MEMORY");
    fake_ble_reset();
    ok(fake_ble_starts() == 0, "no refusal reached the radio");
}

static int32_t a_scan_runs(void)
{
    int32_t scan = start(5000, -127, "scanner");
    ok(scan > 0 && fake_ble_starts() == 1 && fake_ble_last_duration() == 5000, "a scan starts with its duration");
    ok(status().state == CAP_BLE_STATE_RUNNING && status().remaining_ms == 5000, "it runs, all of it remaining");
    ok(start(1000, -127, "scanner") == CAP_BLE_ERR_BUSY && start(1000, -127, "other") == CAP_BLE_ERR_BUSY,
       "a second start while it runs is BUSY, whoever asks");
    fake_ble_advance(1200);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -60, THERMOMETER, sizeof THERMOMETER);
    cap_ble_device_t devices[4];
    uint32_t next = 99;
    ok(cap_ble_scan_read(scan, 0, devices, 4, &next) == 1 && next == 1, "the first report is one change, cursor 1");
    ok(!memcmp(devices[0].address, SENSOR, 6) && devices[0].rssi == -60 && devices[0].connectable &&
           devices[0].first_seen_ms == 1200 && devices[0].name_length == 4 && devices[0].name_complete,
       "the device is kept as heard: address, rssi, connectable, when, name");
    fake_ble_advance(100);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -58, THERMOMETER, sizeof THERMOMETER);
    ok(cap_ble_scan_read(scan, next, devices, 4, &next) == 0 && next == 1,
       "the same advertisement again is no change: the cursor stays");
    ok(cap_ble_scan_read(scan, 0, devices, 4, &next) == 1 && devices[0].rssi == -58 && devices[0].reports == 2 &&
           devices[0].last_seen_ms == 1300,
       "but its rssi, count and last-seen are current");
    return scan;
}

static int32_t a_second_device(int32_t scan)
{
    cap_ble_device_t devices[4];
    uint32_t next;
    const uint8_t only_name[] = {0x04, 0x08, 'P', 'h', 'o'};
    fake_ble_hear(PHONE, CAP_BLE_ADDRESS_RANDOM, 3, -80, only_name, sizeof only_name);
    const uint8_t no_name[] = {0x02, 0x01, 0x1a};
    fake_ble_hear(PHONE, CAP_BLE_ADDRESS_RANDOM, 3, -79, no_name, sizeof no_name);
    ok(cap_ble_scan_read(scan, 1, devices, 4, &next) == 1 && next == 3 && devices[0].sequence == 3,
       "a new address, then new bytes from it: one device, at its latest change");
    ok(devices[0].name_length == 3 && !devices[0].name_complete && !devices[0].connectable &&
           devices[0].advert_length == sizeof no_name,
       "a name it stopped advertising is kept; the advertisement is the latest");
    ok(!strcmp(cap_ble_address_kind(&devices[0]), "random-resolvable"), "its address is a resolvable private one");
    ok(cap_ble_scan_read(scan, 4, devices, 4, &next) == CAP_BLE_ERR_ARGUMENT, "a cursor past the head is ARGUMENT");
    ok(cap_ble_scan_read(scan, 0, devices, 1, &next) == 1 && next == 1 && !memcmp(devices[0].address, SENSOR, 6),
       "with room for one, the oldest change comes first");
    ok(cap_ble_scan_read(scan, next, devices, 1, &next) == 1 && next == 3, "and the next read carries on from it");
    return scan;
}

static void and_ends(int32_t scan)
{
    cap_ble_device_t devices[4];
    uint32_t next;
    const uint8_t no_name[] = {0x02, 0x01, 0x1a};
    fake_ble_advance(3700);
    fake_ble_end(0);
    cap_ble_scan_status_t ended = status();
    ok(ended.state == CAP_BLE_STATE_ENDED && ended.end == CAP_BLE_END_DURATION && ended.elapsed_ms == 5000 &&
           ended.remaining_ms == 0 && ended.devices == 2 && ended.reports == 4 && ended.head == 3,
       "the stack ends it at its duration: ended, why, and every count");
    fake_ble_advance(100);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -40, no_name, sizeof no_name);
    ok(status().reports == 4, "a report after the end is not taken");
    ok(cap_ble_scan_read(scan, 0, devices, 4, &next) == 2, "the table stays readable after the end");
    ok(cap_ble_scan_stop(scan, "scanner") == 0 && status().end == CAP_BLE_END_DURATION && fake_ble_stops() == 0,
       "stopping an ended scan answers 0 and changes nothing");
    int32_t newer = start(1000, -127, "scanner");
    ok(newer == scan + 1 && cap_ble_scan_read(scan, 0, devices, 4, &next) == CAP_BLE_ERR_SCAN,
       "a newer scan replaces the table: the old id is SCAN");
    ok(cap_ble_scan_read(newer, 0, devices, 4, &next) == 0 && next == 0, "and the new table starts empty");
    end_any();
}

static void every_way_a_scan_ends(void)
{
    int32_t scan = start(2000, -127, "scanner");
    ok(cap_ble_scan_stop(scan, "other") == CAP_BLE_ERR_DENIED, "another owner cannot stop it");
    ok(cap_ble_scan_stop(scan + 1, "scanner") == CAP_BLE_ERR_SCAN, "a wrong id cannot stop it");
    ok(cap_ble_scan_stop(scan, "scanner") == 0 && fake_ble_stops() == 1 && status().end == CAP_BLE_END_STOPPED,
       "its owner stops it: the radio is told, the end is `stopped`");
    fake_ble_end(0);
    ok(status().end == CAP_BLE_END_STOPPED, "the stack's late completion does not rewrite why it ended");
    fake_ble_reset();

    scan = start(2000, -127, "script");
    ok(cap_ble_release_owner("other") == 0 && cap_ble_release_owner("script") == 1 &&
           status().end == CAP_BLE_END_STOPPED && fake_ble_stops() == 1,
       "a stopped owner's scan is stopped with it, and only its own");
    fake_ble_reset();

    scan = start(2000, -127, "scanner");
    fake_ble_end(0x213);
    ok(status().end == CAP_BLE_END_STACK && status().stack_code == 0x213, "the stack ending it early says so, code kept");
    fake_ble_reset();

    fake_ble_start_answers(0, false);
    scan = start(2000, -127, "scanner");
    ok(status().state == CAP_BLE_STATE_STARTING && status().elapsed_ms == 0 && status().remaining_ms == 2000,
       "a stack that is still syncing leaves the scan starting");
    fake_ble_advance(CAP_BLE_START_MAX_MS - 1);
    ok(status().state == CAP_BLE_STATE_STARTING, "it may take up to the bound");
    fake_ble_advance(1);
    ok(status().end == CAP_BLE_END_NO_START && fake_ble_stops() == 1, "past it the scan ends `no-start`, cancelled");
    fake_ble_begin();
    ok(status().state == CAP_BLE_STATE_ENDED, "a late begin does not revive it");
    fake_ble_reset();

    fake_ble_start_answers(0, false);
    scan = start(2000, -127, "scanner");
    fake_ble_advance(300);
    const uint8_t flags[] = {0x02, 0x01, 0x06};
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -50, flags, sizeof flags);
    ok(status().state == CAP_BLE_STATE_RUNNING && status().reports == 1, "a report is proof the stack began");
    fake_ble_advance(2000 + 999);
    ok(status().state == CAP_BLE_STATE_RUNNING && status().remaining_ms == 0, "due, and given a grace second");
    fake_ble_advance(1);
    ok(status().end == CAP_BLE_END_OVERRUN && fake_ble_stops() == 1 && status().elapsed_ms == 3000,
       "a stack that never ends it is cancelled: `overrun`, never a scan that runs on");
    fake_ble_reset();

    fake_ble_start_answers(CAP_BLE_ERR_NO_RADIO, true);
    ok(start(2000, -127, "scanner") == CAP_BLE_ERR_NO_RADIO, "a radio that will not start is NO_RADIO");
    ok(status().end == CAP_BLE_END_NO_START && status().stack_code == CAP_BLE_ERR_NO_RADIO,
       "and the status says the scan never began, and why");
    fake_ble_reset();
    ok(fake_ble_lock_depth() == 0, "every lock was released");
}

static void what_is_kept_and_what_is_counted(void)
{
    int32_t scan = start(10000, -70, "scanner");
    const uint8_t flags[] = {0x02, 0x01, 0x06};
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -71, flags, sizeof flags);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, 127, flags, sizeof flags);
    ok(status().reports_weak == 1 && status().devices == 1, "under min_rssi is counted, not kept; no rssi is kept");
    uint8_t address[6] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    for (uint32_t index = 0; index < CAP_BLE_DEVICES_MAX + 5; index++) {
        address[5] = (uint8_t) index;
        fake_ble_hear(address, CAP_BLE_ADDRESS_PUBLIC, 3, -50, flags, sizeof flags);
    }
    cap_ble_scan_status_t full = status();
    ok(full.devices == CAP_BLE_DEVICES_MAX && full.reports_dropped == 6,
       "past the table's size a new address is counted as dropped, never silently lost");
    uint8_t long_advert[CAP_BLE_ADVERT_MAX + 1] = {CAP_BLE_ADVERT_MAX, 0xff};
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -50, long_advert, sizeof long_advert);
    ok(status().reports_dropped == 7, "a report longer than a legacy advertisement is dropped and counted");
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_RANDOM, 0, -50, flags, sizeof flags);
    ok(status().reports_dropped == 8, "the same bytes under the other address type are another device");
    cap_ble_device_t devices[CAP_BLE_DEVICES_MAX];
    uint32_t next;
    ok(cap_ble_scan_read(scan, 0, devices, CAP_BLE_DEVICES_MAX, &next) == (int32_t) CAP_BLE_DEVICES_MAX &&
           next == status().head,
       "every kept device is read back in one pass, the cursor at the head");
    const uint8_t broken_name[] = {0x05, 0x09, 'A', 0xff, 0xc3, 'B'};
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -50, broken_name, sizeof broken_name);
    ok(cap_ble_scan_read(scan, next, devices, 1, &next) == 1 && !memcmp(devices[0].name, "A??B", 4),
       "a name byte that is not UTF-8 is kept as '?'");
    ok(scan > 0 && cap_ble_scan_stop(scan, "scanner") == 0, "stopped");
    end_any();
}

static void advertisements(void)
{
    cap_ble_advert_t advert;
    ok(cap_ble_advert_parse(THERMOMETER, sizeof THERMOMETER, &advert) == 0, "a thermometer's advertisement parses");
    ok(advert.has_flags && advert.flags == 6 && advert.service_count == 2 && advert.services_complete &&
           advert.name.length == 4 && advert.name_complete && advert.service_data_count == 1 &&
           advert.unresolved_count == 0 && !advert.malformed,
       "flags, the service list, the name and the service data are all read");
    ok(cap_ble_advert_parse(NULL, 0, &advert) == 0 && advert.service_count == 0 && !advert.services_complete,
       "nothing is an empty advertisement");
}

static void a_mixed_advertisement(void)
{
    cap_ble_advert_t advert;
    const uint8_t mixed[] = {0x03, 0x02, 0x0f, 0x18, 0x02, 0x0a, 0xf8, 0x03, 0x19, 0xc1, 0x03, 0x05, 0xff, 0x4c,
                             0x00, 0x02, 0x15, 0x02, 0x24, 0x7f, 0x03, 0xee, 0x01, 0x02};
    ok(cap_ble_advert_parse(mixed, sizeof mixed, &advert) == 0, "a mixed advertisement parses");
    ok(advert.service_count == 1 && !advert.services_complete && advert.has_tx_power && advert.tx_power == -8 &&
           advert.has_appearance && advert.appearance == 0x03c1 && advert.has_manufacturer &&
           advert.company == 0x004c && advert.manufacturer_data.length == 2,
       "an incomplete list, tx power, appearance and manufacturer data");
    ok(advert.unresolved_count == 2 && advert.unresolved[0] == 0x24 && advert.unresolved[1] == 0xee,
       "the URI and an unknown type are listed as unresolved, in order");
}

static void advertisements_that_do_not_read(void)
{
    cap_ble_advert_t advert;
    const uint8_t cut[] = {0x02, 0x01, 0x06, 0x09, 0x09, 'a', 'b'};
    ok(cap_ble_advert_parse(cut, sizeof cut, &advert) == 0 && advert.malformed && advert.has_flags &&
           advert.name.length == 0,
       "a length past the end is flagged malformed, and nothing past it is read");
    const uint8_t padded[] = {0x02, 0x01, 0x06, 0x00, 0x00, 0x00};
    ok(cap_ble_advert_parse(padded, sizeof padded, &advert) == 0 && !advert.malformed && advert.has_flags,
       "zero padding ends the advertisement cleanly");
    const uint8_t odd_list[] = {0x04, 0x03, 0x0f, 0x18, 0x0a};
    ok(cap_ble_advert_parse(odd_list, sizeof odd_list, &advert) == 0 && advert.service_count == 0 &&
           advert.unresolved_count == 1 && advert.unresolved[0] == 0x03,
       "a 16-bit list of odd length is not guessed at: unresolved");
    uint8_t many[CAP_BLE_ADVERT_MAX] = {0x1d, 0x03};
    for (size_t index = 0; index < 14; index++) many[2 + index * 2] = (uint8_t) index;
    ok(cap_ble_advert_parse(many, 2 + 28, &advert) == 0 && advert.service_count == CAP_BLE_SERVICES_MAX &&
           advert.unresolved_count == 0,
       "fourteen 16-bit UUIDs, the most 31 bytes hold, all fit");
    ok(cap_ble_advert_parse(many, 300, &advert) == CAP_BLE_ERR_ARGUMENT, "over 255 bytes is ARGUMENT");
}

static void names(void)
{
    char text[37];
    const uint8_t battery[] = {0x0f, 0x18};
    ok(cap_ble_uuid_text(battery, 2, text, sizeof text) == 4 && !strcmp(text, "180f"), "a 16-bit UUID prints as 180f");
    const uint8_t on_base[] = {0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0x95, 0xfe,
                               0x00, 0x00};
    ok(cap_ble_uuid_text(on_base, 16, text, sizeof text) == 36 && !strcmp(text, "0000fe95-0000-1000-8000-00805f9b34fb"),
       "a 128-bit UUID prints in the canonical form");
    ok(cap_ble_uuid_text(on_base, 16, text, 36) == CAP_BLE_ERR_SIZE && cap_ble_uuid_text(on_base, 3, text, 37) ==
           CAP_BLE_ERR_ARGUMENT,
       "too little room is SIZE, a length that is no UUID is ARGUMENT");
    ok(!strcmp(cap_ble_service_name(battery, 2), "Battery"), "0x180F is the Battery service");
    ok(!strcmp(cap_ble_service_name(on_base, 16), "Xiaomi"), "a 128-bit UUID on the base is named by its short form");
    const uint8_t thirty_two[] = {0x1a, 0x18, 0x00, 0x00};
    ok(!strcmp(cap_ble_service_name(thirty_two, 4), "Environmental Sensing"), "so is a 32-bit one");
    const uint8_t unknown[] = {0x34, 0x12};
    uint8_t vendor[16];
    memcpy(vendor, on_base, 16);
    vendor[0] ^= 1;
    ok(!cap_ble_service_name(unknown, 2) && !cap_ble_service_name(vendor, 16), "an unknown UUID has no name: NULL");
    ok(!strcmp(cap_ble_error_name(CAP_BLE_ERR_BUSY), "busy") && !strcmp(cap_ble_error_name(5), "ok") &&
           !strcmp(cap_ble_error_name(-99), "unknown") && !strcmp(cap_ble_end_name(CAP_BLE_END_NO_START), "no-start") &&
           !strcmp(cap_ble_state_name(CAP_BLE_STATE_STARTING), "starting"),
       "every code, state and end has its name");
    cap_ble_device_t device = {.address = {0xc4}, .address_type = CAP_BLE_ADDRESS_RANDOM};
    ok(!strcmp(cap_ble_address_kind(&device), "random-static"), "top bits 11: a static random address");
}

static void json(void)
{
    cap_ble_device_t device = {.address = {0xa4, 0xc1, 0x38, 0x01, 0x02, 0x03}, .connectable = true, .rssi = -60,
                               .reports = 2, .first_seen_ms = 1200, .last_seen_ms = 1300, .name = "ATC1",
                               .name_length = 4, .name_complete = true, .advert_length = sizeof THERMOMETER};
    memcpy(device.advert, THERMOMETER, sizeof THERMOMETER);
    char out[CAP_BLE_DEVICE_JSON_MAX];
    int32_t length = cap_ble_device_json(&device, out, sizeof out);
    const char *expected =
        "{\"address\":\"a4:c1:38:01:02:03\",\"address_type\":\"public\",\"connectable\":true,\"rssi\":-60,"
        "\"reports\":2,\"first_seen_ms\":1200,\"last_seen_ms\":1300,\"name\":\"ATC1\",\"name_complete\":true,"
        "\"services\":[{\"uuid\":\"181a\",\"name\":\"Environmental Sensing\"},{\"uuid\":\"1234\",\"name\":null}],"
        "\"services_complete\":true,\"service_data\":[{\"uuid\":\"fcd2\",\"data\":\"4002c4\"}],"
        "\"manufacturer\":null,\"tx_power\":null,\"appearance\":null,\"flags\":6,\"unresolved\":[],"
        "\"malformed\":false,\"advert\":\"02010605031a1834120509415443310616d2fc4002c4\"}";
    ok(length == (int32_t) strlen(expected) && !strcmp(out, expected), "a device's JSON is exactly the documented shape");
    if (strcmp(out, expected)) printf("  got  %s\n", out);
    ok(cap_ble_device_json(&device, out, (size_t) length) == CAP_BLE_ERR_SIZE, "one byte short is SIZE, not a cut");

    /* The largest: fourteen of the longest-named services, then the longest name in quotes and control bytes. */
    cap_ble_device_t worst = {.address_type = CAP_BLE_ADDRESS_RANDOM, .rssi = -128, .reports = UINT32_MAX,
                              .first_seen_ms = UINT32_MAX, .last_seen_ms = UINT32_MAX,
                              .name_length = CAP_BLE_NAME_MAX, .advert_length = 30};
    memset(worst.name, 0x01, CAP_BLE_NAME_MAX);
    worst.advert[0] = 29;
    worst.advert[1] = 0x03;
    for (size_t index = 0; index < 14; index++) {
        worst.advert[2 + index * 2] = 0x1f;
        worst.advert[3 + index * 2] = 0x18;   /* 0x181F, "Continuous Glucose Monitoring" */
    }
    length = cap_ble_device_json(&worst, out, sizeof out);
    ok(length > 0 && strstr(out, "\\u0001"), "the largest device still fits CAP_BLE_DEVICE_JSON_MAX, escaped");
    printf("  the largest device JSON is %d of %u bytes\n", (int) length, CAP_BLE_DEVICE_JSON_MAX);
    cap_ble_scan_status_t ended = {.scan = 7, .state = CAP_BLE_STATE_ENDED, .end = CAP_BLE_END_OVERRUN,
                                   .duration_ms = 5000, .elapsed_ms = 6000, .min_rssi = -90, .devices = 3,
                                   .reports = 40, .reports_dropped = 1, .reports_weak = 2, .head = 9};
    const char *status_expected =
        "{\"scan\":7,\"state\":\"ended\",\"end\":\"overrun\",\"stack_code\":0,\"duration_ms\":5000,\"elapsed_ms\":6000,"
        "\"remaining_ms\":0,\"min_rssi\":-90,\"device_count\":3,\"reports\":40,\"reports_dropped\":1,"
        "\"reports_weak\":2,\"head\":9}";
    ok(cap_ble_status_json(&ended, out, sizeof out) == (int32_t) strlen(status_expected) && !strcmp(out, status_expected),
       "a status's JSON is exactly the documented shape");
    cap_ble_scan_status_t widest = {.scan = INT32_MIN, .state = CAP_BLE_STATE_STARTING, .end = CAP_BLE_END_NO_START,
                                    .stack_code = INT32_MIN, .duration_ms = UINT32_MAX, .elapsed_ms = UINT32_MAX,
                                    .remaining_ms = UINT32_MAX, .min_rssi = -128, .devices = UINT32_MAX,
                                    .reports = UINT32_MAX, .reports_dropped = UINT32_MAX,
                                    .reports_weak = UINT32_MAX, .head = UINT32_MAX};
    ok(cap_ble_status_json(&widest, out, CAP_BLE_STATUS_JSON_MAX) > 0, "the widest status fits CAP_BLE_STATUS_JSON_MAX");
    cap_ble_device_t apple = {.advert_length = 6, .advert = {0x05, 0xff, 0x4c, 0x00, 0x02, 0x15}};
    ok(cap_ble_device_json(&apple, out, sizeof out) > 0 && strstr(out, "\"manufacturer\":{\"company\":76,\"data\":\"0215\"}"),
       "manufacturer data is the company as a number and the rest as hex");
    cap_ble_device_t quoted = {.name = "a\"b\\", .name_length = 4};
    ok(cap_ble_device_json(&quoted, out, sizeof out) > 0 && strstr(out, "\"name\":\"a\\\"b\\\\\""),
       "quotes and backslashes in a name are escaped");
}

int main(void)
{
    refusals();
    and_ends(a_second_device(a_scan_runs()));
    every_way_a_scan_ends();
    what_is_kept_and_what_is_counted();
    advertisements();
    a_mixed_advertisement();
    advertisements_that_do_not_read();
    names();
    json();
    printf("test_cap_ble: %d/%d passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
