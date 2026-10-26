/* @req PLG-109 @req PLG-110
 *
 * cap_ble.c, unchanged, over the mock radio in fake_cap_ble.c: a scan always ends and says why, the table keeps
 * what it can and counts what it cannot, the cursor hands each change over once, and an advertisement is read
 * where the specification defines it and kept whole where it does not. A connection reaches only its grant,
 * discovers, reads, writes and subscribes over the mock GATT server, and always ends by name.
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
    cap_ble_scan_request_t request = {.duration_ms = duration_ms, .min_rssi = min_rssi};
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

static void scan_modes(void)
{
    cap_ble_scan_request_t unknown = {1000, -127, (cap_ble_scan_mode_t) 2};
    ok(cap_ble_scan_start(&unknown, "scanner") == CAP_BLE_ERR_ARGUMENT && fake_ble_starts() == 0,
       "a mode that is neither passive nor active is refused before the radio");
    ok(cap_ble_scan_mode_parse("active") == CAP_BLE_SCAN_ACTIVE && cap_ble_scan_mode_parse("passive") == 0 &&
           cap_ble_scan_mode_parse("Active") == CAP_BLE_ERR_ARGUMENT &&
           cap_ble_scan_mode_parse(NULL) == CAP_BLE_ERR_ARGUMENT,
       "a mode is named \"passive\" or \"active\", exactly, and no other text is one");
    ok(!strcmp(cap_ble_scan_mode_name(CAP_BLE_SCAN_ACTIVE), "active") && !cap_ble_scan_mode_name(9)[0], "and back");
    ok(start(1000, -127, "scanner") > 0 && !fake_ble_last_active() && status().mode == CAP_BLE_SCAN_PASSIVE,
       "a request that names no mode is passive");
    end_any();
}

/* An active scan's scan response is kept apart from the advertisement, and a name in it is the device's. */
static void an_active_scan(void)
{
    cap_ble_scan_request_t request = {5000, -127, CAP_BLE_SCAN_ACTIVE};
    int32_t scan = cap_ble_scan_start(&request, "scanner");
    ok(scan > 0 && fake_ble_last_active() && status().mode == CAP_BLE_SCAN_ACTIVE,
       "an active scan asks the radio for one");
    const uint8_t flags[] = {0x02, 0x01, 0x06};
    const uint8_t response[] = {0x05, 0x09, 'L', 'a', 'm', 'p'};
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -60, flags, sizeof flags);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 4, -61, response, sizeof response);
    cap_ble_device_t device;
    uint32_t next;
    ok(cap_ble_scan_read(scan, 0, &device, 1, &next) == 1 && next == 2 && device.connectable &&
           device.advert_length == sizeof flags && device.response_length == sizeof response &&
           !memcmp(device.response, response, sizeof response) && !memcmp(device.name, "Lamp", 4),
       "the response is kept beside the advertisement, its name is the device's, and it stays connectable");
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 0, -60, flags, sizeof flags);
    fake_ble_hear(SENSOR, CAP_BLE_ADDRESS_PUBLIC, 4, -60, response, sizeof response);
    ok(cap_ble_scan_read(scan, next, &device, 1, &next) == 0 && status().head == 2,
       "the same advertisement and response again change nothing");
    ok(cap_ble_scan_stop(scan, "scanner") == 0, "stopped");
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
        "\"malformed\":false,\"advert\":\"02010605031a1834120509415443310616d2fc4002c4\",\"response\":\"\"}";
    ok(length == (int32_t) strlen(expected) && !strcmp(out, expected), "a device's JSON is exactly the documented shape");
    if (strcmp(out, expected)) printf("  got  %s\n", out);
    ok(cap_ble_device_json(&device, out, (size_t) length) == CAP_BLE_ERR_SIZE, "one byte short is SIZE, not a cut");

    /* The largest: fourteen of the longest-named services, then the longest name in quotes and control bytes. */
    cap_ble_device_t worst = {.address_type = CAP_BLE_ADDRESS_RANDOM, .rssi = -128, .reports = UINT32_MAX,
                              .first_seen_ms = UINT32_MAX, .last_seen_ms = UINT32_MAX,
                              .name_length = CAP_BLE_NAME_MAX, .advert_length = 30,
                              .response_length = CAP_BLE_ADVERT_MAX};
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
        "\"remaining_ms\":0,\"min_rssi\":-90,\"mode\":\"passive\",\"device_count\":3,\"reports\":40,\"reports_dropped\":1,"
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

/* ------------------------------------------------------------------------------- the central role -- @req PLG-110 */

static const uint8_t ENVIRONMENT[2] = {0x1a, 0x18}, BATTERY[2] = {0x0f, 0x18}, GAP[2] = {0x00, 0x18};
static const uint8_t TEMPERATURE[2] = {0x6e, 0x2a}, HUMIDITY[2] = {0x6f, 0x2a}, LEVEL[2] = {0x19, 0x2a},
                     DEVICE_NAME[2] = {0x00, 0x2a};
/* A vendor characteristic: 6e400002-b5a3-f393-e0a9-e50e24dcca9e, least significant byte first. */
static const uint8_t VENDOR[16] = {0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                                   0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e};
static const uint8_t THERMOMETER_ADDRESS[6] = {0xe1, 0x22, 0x33, 0x44, 0x55, 0x66};   /* random static */
enum { NAME_HANDLE = 3, TEMPERATURE_HANDLE = 8, HUMIDITY_HANDLE = 11, VENDOR_HANDLE = 14, LEVEL_HANDLE = 17 };
static uint8_t s_long_value[150];

/* A thermometer: GAP (1..5), Environmental Sensing (6..14: temperature notifies, humidity indicates, a vendor
 * characteristic of 150 bytes), Battery (15..18). Heard in a scan as "ATC_1234", random static. */
static void thermometer(void)
{
    cap_ble_release_owner("agent");
    end_any();
    for (size_t index = 0; index < sizeof s_long_value; index++) s_long_value[index] = (uint8_t) index;
    static const uint8_t TWENTY_ONE[2] = {0x34, 0x08}, HALF[2] = {0x88, 0x13}, NAME[] = "ATC_1234", FULL[1] = {87};
    fake_ble_gatt_service(GAP, 2, 1, 5);
    fake_ble_gatt_characteristic(DEVICE_NAME, 2, NAME_HANDLE, CAP_BLE_PROPERTY_READ, 0, NAME, 8);
    fake_ble_gatt_service(ENVIRONMENT, 2, 6, 14);
    fake_ble_gatt_characteristic(TEMPERATURE, 2, TEMPERATURE_HANDLE, CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY, 9,
                                 TWENTY_ONE, 2);
    fake_ble_gatt_characteristic(HUMIDITY, 2, HUMIDITY_HANDLE, CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_INDICATE, 12,
                                 HALF, 2);
    fake_ble_gatt_characteristic(VENDOR, 16, VENDOR_HANDLE,
                                 CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_WRITE | CAP_BLE_PROPERTY_WRITE_NO_RESPONSE, 0,
                                 s_long_value, sizeof s_long_value);
    fake_ble_gatt_service(BATTERY, 2, 15, 18);
    fake_ble_gatt_characteristic(LEVEL, 2, LEVEL_HANDLE, CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_NOTIFY, 18, FULL, 1);
}

static void heard(const uint8_t address[6], const char *name)
{
    uint8_t advert[31] = {0x02, 0x01, 0x06, (uint8_t) (strlen(name) + 1), 0x09};
    memcpy(advert + 5, name, strlen(name));
    int32_t scan = start(1000, -127, "scanner");
    fake_ble_hear(address, CAP_BLE_ADDRESS_RANDOM, 0, -50, advert, 5 + strlen(name));
    cap_ble_scan_stop(scan, "scanner");
}

static cap_ble_grant_t grant(const char *text)
{
    cap_ble_grant_t out = {0};
    if (cap_ble_grant_parse(text, "agent", &out)) printf("  (grant %s did not parse)\n", text);
    return out;
}

static cap_ble_link_status_t link_status(void)
{
    cap_ble_link_status_t out;
    cap_ble_link_status(&out);
    return out;
}

static cap_ble_operation_t result(int32_t connection, int32_t operation)
{
    cap_ble_operation_t out = {0};
    cap_ble_operation_result(connection, operation, &out);
    return out;
}

static void grants(void)
{
    cap_ble_grant_t parsed;
    ok(cap_ble_grant_parse("a4:C1:38:01:02:03/180f", "agent", &parsed) == 0 && parsed.by_address &&
           parsed.address[0] == 0xa4 && parsed.address[1] == 0xc1 && parsed.service_count == 1 &&
           parsed.services[0].length == 2 && parsed.services[0].bytes[0] == 0x0f && !strcmp(parsed.owner, "agent"),
       "an address grant: the address most significant first, a 16-bit UUID little-endian");
    ok(cap_ble_grant_parse("ATC_*/181a,0000180f,6e400001-b5a3-f393-e0a9-e50e24dcca9e", "agent", &parsed) == 0 &&
           !parsed.by_address && !strcmp(parsed.name_pattern, "ATC_*") && parsed.service_count == 3 &&
           parsed.services[1].length == 4 && parsed.services[2].length == 16 && parsed.services[2].bytes[15] == 0x6e,
       "a name pattern with 16-, 32- and 128-bit services");
    const char *bad[] = {"ATC_*", "ATC_*/", "/180f", "ATC_*/180f,", "ATC_*/18f", "A B/180f", "ATC_*/1801,1802,1803,1804,1805",
                         "a/6e400001-b5a3-f393-e0a9e50e24dcca9e", "a,b/180f", "123456789012345678901234567890/180f"};
    for (size_t index = 0; index < sizeof bad / sizeof bad[0]; index++)
        ok(cap_ble_grant_parse(bad[index], "agent", &parsed) == CAP_BLE_ERR_ARGUMENT, bad[index]);
    ok(cap_ble_grant_parse("x/180f", "", &parsed) == CAP_BLE_ERR_ARGUMENT, "a grant needs an owner");
    ok(cap_ble_grant_for("no-such-plugin", &parsed) == CAP_BLE_ERR_NOT_GRANTED, "a plugin without a manifest grant has none");
}

static void connect_refusals(void)
{
    thermometer();
    cap_ble_grant_t pattern = grant("ATC_*/181a,180f");
    fake_ble_allocation_fails(true);
    ok(cap_ble_connect(&pattern, NULL, 5000) == CAP_BLE_ERR_NO_MEMORY && fake_ble_connects() == 0,
       "no memory for the tables: refused, the radio untouched");
    fake_ble_allocation_fails(false);
    ok(cap_ble_connect(NULL, NULL, 5000) == CAP_BLE_ERR_ARGUMENT, "no grant is refused");
    ok(cap_ble_connect(&pattern, NULL, 0) == CAP_BLE_ERR_ARGUMENT &&
           cap_ble_connect(&pattern, NULL, CAP_BLE_CONNECT_MAX_MS + 1) == CAP_BLE_ERR_ARGUMENT,
       "a timeout outside 1..10000 ms is refused");
    heard(SENSOR, "Kitchen");
    ok(cap_ble_connect(&pattern, NULL, 5000) == CAP_BLE_ERR_NOT_FOUND, "a pattern the latest scan never heard: not-found");
    cap_ble_grant_t other = grant("a4:c1:38:01:02:03/181a");
    ok(cap_ble_connect(&other, THERMOMETER_ADDRESS, 5000) == CAP_BLE_ERR_NOT_GRANTED,
       "an address outside an address grant: not-granted");
    ok(cap_ble_connect(&pattern, SENSOR, 5000) == CAP_BLE_ERR_NOT_GRANTED,
       "an address whose heard name does not match the pattern: not-granted");
    int32_t scan = start(5000, -127, "scanner");
    uint8_t named[31] = {0x02, 0x01, 0x06, 0x09, 0x09, 'A', 'T', 'C', '_', '1', '2', '3', '4'};
    fake_ble_hear(THERMOMETER_ADDRESS, CAP_BLE_ADDRESS_RANDOM, 0, -50, named, 13);
    fake_ble_hear(PHONE, CAP_BLE_ADDRESS_RANDOM, 0, -50, named, 13);
    ok(cap_ble_connect(&pattern, THERMOMETER_ADDRESS, 5000) == CAP_BLE_ERR_BUSY, "no connect while a scan runs");
    cap_ble_scan_stop(scan, "scanner");
    ok(cap_ble_connect(&pattern, NULL, 5000) == CAP_BLE_ERR_AMBIGUOUS, "two devices match the pattern: ambiguous");
    ok(fake_ble_connects() == 0 && fake_ble_lock_depth() == 0, "none of these reached the radio; every lock released");
    fake_ble_connect_answers(CAP_BLE_ERR_NO_RADIO, true);
    ok(cap_ble_connect(&pattern, THERMOMETER_ADDRESS, 5000) == CAP_BLE_ERR_NO_RADIO, "a radio that will not start");
    cap_ble_link_status_t now = link_status();
    ok(now.state == CAP_BLE_LINK_ENDED && now.end == CAP_BLE_LINK_END_CONNECT_FAILED && now.stack_code == CAP_BLE_ERR_NO_RADIO,
       "and the connection it would have been ended connect-failed, the code kept");
}

/* The thermometer connected under "ATC_*" + Environmental Sensing and Battery; the connection id. */
static int32_t connected(void)
{
    thermometer();
    heard(THERMOMETER_ADDRESS, "ATC_1234");
    cap_ble_grant_t pattern = grant("ATC_*/181a,180f");
    return cap_ble_connect(&pattern, NULL, 5000);
}

static void connect_and_discover(void)
{
    int32_t connection = connected();
    uint8_t type = 9;
    const uint8_t *target = fake_ble_last_target(&type);
    ok(connection > 0 && !memcmp(target, THERMOMETER_ADDRESS, 6) && type == CAP_BLE_ADDRESS_RANDOM,
       "the pattern resolved to the one heard address, its random type from the scan");
    cap_ble_link_status_t now = link_status();
    ok(now.connection == connection && now.state == CAP_BLE_LINK_READY && now.services == 3 && now.characteristics == 4 &&
           now.mtu == 23 && !memcmp(now.address, THERMOMETER_ADDRESS, 6),
       "ready: three services listed, four characteristics of the two granted ones");
    cap_ble_service_t services[4];
    ok(cap_ble_services_read(connection, 0, services, 4) == 3 && !services[0].granted && services[1].granted &&
           services[2].granted && services[1].start_handle == 6 && services[1].end_handle == 14,
       "every service is listed, GAP not granted");
}

static void discovered_characteristics(void)
{
    int32_t connection = connected();
    cap_ble_characteristic_t found[6];
    ok(cap_ble_characteristics_read(connection, 0, found, 6) == 4 && found[0].value_handle == TEMPERATURE_HANDLE &&
           found[0].configuration_handle == 9 && found[0].end_handle == 9 && found[1].configuration_handle == 12 &&
           found[2].configuration_handle == 0 && found[2].uuid.length == 16 && found[3].service == 2 &&
           found[3].configuration_handle == 18,
       "characteristics of granted services only, each with its configuration descriptor where it has one");
    ok(cap_ble_characteristics_read(connection, 3, found, 6) == 1, "a table read from an index");
    ok(!strcmp(cap_ble_characteristic_name(TEMPERATURE, 2), "Temperature") &&
           !strcmp(cap_ble_characteristic_name(LEVEL, 2), "Battery Level") && !cap_ble_characteristic_name(VENDOR, 16),
       "characteristics named from the SIG list, a vendor UUID not");
    cap_ble_grant_t again = grant("ATC_*/181a");
    ok(cap_ble_connect(&again, NULL, 5000) == CAP_BLE_ERR_BUSY && start(1000, -127, "scanner") == CAP_BLE_ERR_BUSY,
       "one connection at a time, and no scan beside it");
}

static void reads_and_writes(void)
{
    int32_t connection = connected();
    int32_t read = cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent");
    cap_ble_operation_t answer = result(connection, read);
    ok(read > 0 && answer.state == CAP_BLE_OPERATION_DONE && answer.length == 2 && answer.value[0] == 0x34 &&
           answer.value[1] == 0x08 && !answer.truncated,
       "a read answers the value");
    read = cap_ble_value_read(connection, VENDOR_HANDLE, "agent");
    answer = result(connection, read);
    ok(answer.state == CAP_BLE_OPERATION_DONE && answer.length == 150 && answer.truncated && answer.value[127] == 127,
       "a long value is read in fragments: 128 bytes kept, its whole length said, truncated");
    ok(cap_ble_value_read(connection, NAME_HANDLE, "agent") == CAP_BLE_ERR_HANDLE,
       "a characteristic of an ungranted service is not reachable");
    ok(cap_ble_value_read(connection, 99, "agent") == CAP_BLE_ERR_HANDLE, "nor an unknown handle");
    ok(cap_ble_value_read(connection, TEMPERATURE_HANDLE, "someone") == CAP_BLE_ERR_DENIED, "another owner is denied");
    ok(cap_ble_value_read(connection + 1, TEMPERATURE_HANDLE, "agent") == CAP_BLE_ERR_CONNECTION, "an unknown connection");
    static const uint8_t COMMAND[20] = {1, 2, 3};
    int32_t write = cap_ble_value_write(connection, VENDOR_HANDLE, COMMAND, 20, true, "agent");
    uint8_t stored[32];
    ok(write > 0 && result(connection, write).state == CAP_BLE_OPERATION_DONE &&
           fake_ble_gatt_value(VENDOR_HANDLE, stored, sizeof stored) == 20 && stored[2] == 3,
       "a write with response is done once the peer answers, and the peer has the bytes");
    write = cap_ble_value_write(connection, VENDOR_HANDLE, COMMAND, 3, false, "agent");
    ok(write > 0 && result(connection, write).state == CAP_BLE_OPERATION_DONE, "a write without response is done at once");
    ok(cap_ble_value_write(connection, VENDOR_HANDLE, COMMAND, 21, true, "agent") == CAP_BLE_ERR_TOO_LONG,
       "a write over the MTU less 3 is too long");
    ok(cap_ble_value_write(connection, TEMPERATURE_HANDLE, COMMAND, 1, true, "agent") == CAP_BLE_ERR_NOT_PERMITTED,
       "a write to a characteristic that does not declare it");
    fake_ble_gatt_hold(true);
    read = cap_ble_value_read(connection, HUMIDITY_HANDLE, "agent");
    ok(result(connection, read).state == CAP_BLE_OPERATION_PENDING &&
           cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent") == CAP_BLE_ERR_BUSY,
       "one operation at a time: the next is busy while one is pending");
    ok(cap_ble_operation_result(connection, read - 1, &answer) == CAP_BLE_ERR_ARGUMENT, "only the latest is kept");
    fake_ble_gatt_answer();
    ok(result(connection, read).state == CAP_BLE_OPERATION_DONE, "the answer completes it");
    fake_ble_gatt_hold(false);
}

static void refused_by_the_peer(void)
{
    int32_t connection = connected();
    struct {
        uint8_t att_error;
        int32_t error;
    } const CASES[] = {{0x05, CAP_BLE_ERR_PAIRING}, {0x08, CAP_BLE_ERR_PAIRING}, {0x0F, CAP_BLE_ERR_ENCRYPTION},
                       {0x0C, CAP_BLE_ERR_ENCRYPTION}, {0x02, CAP_BLE_ERR_ATT}};
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        fake_ble_gatt_fails(CASES[index].att_error);
        cap_ble_operation_t answer = result(connection, cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent"));
        ok(answer.state == CAP_BLE_OPERATION_FAILED && answer.error == CASES[index].error &&
               answer.att_error == CASES[index].att_error,
           cap_ble_error_name(CASES[index].error));
    }
    static const uint8_t COMMAND[1] = {9};
    fake_ble_gatt_fails(0x0F);
    cap_ble_operation_t answer = result(connection, cap_ble_value_write(connection, VENDOR_HANDLE, COMMAND, 1, true, "agent"));
    uint8_t stored[4];
    ok(answer.error == CAP_BLE_ERR_ENCRYPTION && fake_ble_gatt_value(VENDOR_HANDLE, stored, sizeof stored) == 150,
       "a write the peer refuses for encryption fails by name and changes nothing");
    ok(link_status().state == CAP_BLE_LINK_READY, "the link stays up after a refused operation");
    char out[CAP_BLE_LINK_JSON_MAX];
    ok(cap_ble_operation_json(&answer, out, sizeof out) > 0 &&
           strstr(out, "\"state\":\"failed\",\"error\":\"encryption-required\",\"att_error\":15,"
                       "\"att_error_name\":\"insufficient-encryption\""),
       "its JSON names the refusal and the ATT error");
}

static void subscriptions(void)
{
    int32_t connection = connected();
    int32_t subscribe = cap_ble_subscribe(connection, TEMPERATURE_HANDLE, CAP_BLE_SUBSCRIBE_NOTIFY, "agent");
    uint8_t stored[4];
    cap_ble_characteristic_t found[1];
    cap_ble_characteristics_read(connection, 0, found, 1);
    ok(subscribe > 0 && result(connection, subscribe).state == CAP_BLE_OPERATION_DONE &&
           fake_ble_gatt_value(9, stored, sizeof stored) == 2 && stored[0] == 1 && stored[1] == 0 &&
           found[0].subscribed == CAP_BLE_SUBSCRIBE_NOTIFY,
       "subscribing writes 0x0001 to the configuration descriptor and says so");
    ok(cap_ble_subscribe(connection, HUMIDITY_HANDLE, CAP_BLE_SUBSCRIBE_INDICATE, "agent") > 0 &&
           fake_ble_gatt_value(12, stored, sizeof stored) == 2 && stored[0] == 2,
       "indications are 0x0002");
    ok(cap_ble_subscribe(connection, TEMPERATURE_HANDLE, CAP_BLE_SUBSCRIBE_INDICATE, "agent") == CAP_BLE_ERR_NOT_PERMITTED &&
           cap_ble_subscribe(connection, VENDOR_HANDLE, CAP_BLE_SUBSCRIBE_NOTIFY, "agent") == CAP_BLE_ERR_NOT_PERMITTED,
       "a mode the characteristic lacks, or no configuration descriptor, is not permitted");
    ok(cap_ble_subscribe(connection, TEMPERATURE_HANDLE, CAP_BLE_SUBSCRIBE_OFF, "agent") > 0 &&
           fake_ble_gatt_value(9, stored, sizeof stored) == 2 && stored[0] == 0,
       "unsubscribing writes 0x0000");
}

/* Connected, three notifications of the temperature and one indication of the humidity sent; the connection id. */
static int32_t four_notified(void)
{
    int32_t connection = connected();
    for (uint8_t value = 1; value <= 3; value++) fake_ble_notify(TEMPERATURE_HANDLE, &value, 1, false);
    fake_ble_notify(HUMIDITY_HANDLE, (const uint8_t[]) {0x55}, 1, true);
    return connection;
}

static void notification_pages(void)
{
    int32_t connection = four_notified();
    cap_ble_notification_t got[32];
    uint32_t next = 0, skipped = 9;
    ok(cap_ble_notifications_read(connection, 0, got, 3, &next, &skipped) == 3 && next == 3 && skipped == 0 &&
           got[0].value[0] == 1 && got[2].value[0] == 3 && got[0].sequence == 1 && !got[0].indication,
       "notifications read in order, a page at a time");
    ok(cap_ble_notifications_read(connection, next, got, 32, &next, &skipped) == 1 && got[0].indication && next == 4,
       "the next page from the cursor: the indication");
    ok(cap_ble_notifications_read(connection, next, got, 32, &next, &skipped) == 0 && next == 4,
       "caught up: nothing, the cursor stays");
}

static void notification_overflow(void)
{
    int32_t connection = four_notified();
    cap_ble_notification_t got[32];
    uint32_t next = 0, skipped = 0;
    cap_ble_notifications_read(connection, 0, got, 32, &next, &skipped);
    for (uint8_t value = 0; value < 20; value++) fake_ble_notify(TEMPERATURE_HANDLE, &value, 1, false);
    cap_ble_link_status_t now = link_status();
    ok(now.head == 24 && now.notifications_dropped == 4, "a full ring overwrites the oldest unread, and counts them");
    ok(cap_ble_notifications_read(connection, 4, got, 32, &next, &skipped) == 16 && skipped == 4 &&
           got[0].sequence == 9 && next == 24,
       "a read from behind the ring says how many it skipped");
    fake_ble_notify(200, (const uint8_t[]) {1}, 1, false);
    uint8_t large[200] = {0};
    fake_ble_notify(TEMPERATURE_HANDLE, large, sizeof large, false);
    now = link_status();
    ok(now.notifications_unknown == 1 && now.head == 25, "a handle no characteristic has is counted, not kept");
    ok(cap_ble_notifications_read(connection, 24, got, 1, &next, &skipped) == 1 && got[0].length == 200 && got[0].truncated,
       "a notification over 128 bytes says its length and truncated");
    ok(cap_ble_notifications_read(connection, 26, got, 1, &next, &skipped) == CAP_BLE_ERR_ARGUMENT,
       "a cursor past the head is refused");
    char out[CAP_BLE_LINK_JSON_MAX];
    ok(cap_ble_notification_json(&got[0], out, sizeof out) > 0 && strstr(out, "\"kind\":\"notify\",") &&
           strstr(out, "\"length\":200,\"truncated\":true"),
       "a notification's JSON");
}

static void link_lost(void)
{
    int32_t connection = connected();
    fake_ble_gatt_hold(true);
    int32_t read = cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent");
    fake_ble_link_down(0x08);
    cap_ble_link_status_t now = link_status();
    ok(now.state == CAP_BLE_LINK_ENDED && now.end == CAP_BLE_LINK_END_LINK_LOST && now.stack_code == 8,
       "a supervision timeout ends it link-lost");
    ok(result(connection, read).error == CAP_BLE_ERR_CONNECTION, "and fails the pending operation by name");
    ok(cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent") == CAP_BLE_ERR_CONNECTION,
       "an ended connection takes no operation");
    cap_ble_service_t services[4];
    ok(cap_ble_services_read(connection, 0, services, 4) == 3, "its tables stay readable");
    fake_ble_gatt_hold(false);
}

static void ends_by_reason(void)
{
    struct {
        int32_t hci_reason;
        cap_ble_link_end_t end;
    } const REASONS[] = {{0x13, CAP_BLE_LINK_END_PEER}, {0x05, CAP_BLE_LINK_END_PAIRING}, {0x3B, CAP_BLE_LINK_END_STACK}};
    for (size_t index = 0; index < sizeof REASONS / sizeof REASONS[0]; index++) {
        connected();
        fake_ble_link_down(REASONS[index].hci_reason);
        ok(link_status().end == REASONS[index].end, cap_ble_link_end_name(REASONS[index].end));
    }

    int32_t connection = connected();
    ok(cap_ble_disconnect(connection, "someone") == CAP_BLE_ERR_DENIED, "another owner may not disconnect it");
    ok(cap_ble_disconnect(connection, "agent") == 0 && link_status().end == CAP_BLE_LINK_END_REQUESTED &&
           fake_ble_disconnects() == 1 && cap_ble_disconnect(connection, "agent") == 0,
       "disconnect ends it requested, the radio told; twice is harmless");
    connected();
    ok(cap_ble_release_owner("agent") == 1 && link_status().end == CAP_BLE_LINK_END_REQUESTED,
       "an owner that stops closes its connection");
}

static void operation_timeout(void)
{
    int32_t connection = connected();
    fake_ble_gatt_hold(true);
    int32_t read = cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent");
    fake_ble_advance(CAP_BLE_OPERATION_MAX_MS - 1);
    ok(link_status().state == CAP_BLE_LINK_READY, "an operation may take up to 10 s");
    fake_ble_advance(1);
    cap_ble_link_status_t now = link_status();
    ok(now.end == CAP_BLE_LINK_END_TIMEOUT && result(connection, read).error == CAP_BLE_ERR_TIMEOUT &&
           fake_ble_disconnects() == 1,
       "one unanswered past it fails timeout, and the link is dropped");
}

static void connect_timeouts(void)
{
    thermometer();
    heard(THERMOMETER_ADDRESS, "ATC_1234");
    cap_ble_grant_t pattern = grant("ATC_*/181a");
    fake_ble_gatt_hold(true);
    int32_t connection = cap_ble_connect(&pattern, NULL, 5000);
    ok(link_status().state == CAP_BLE_LINK_DISCOVERING &&
           cap_ble_value_read(connection, TEMPERATURE_HANDLE, "agent") == CAP_BLE_ERR_NOT_READY &&
           cap_ble_services_read(connection, 0, NULL, 0) == CAP_BLE_ERR_NOT_READY,
       "while discovering, operations and tables are not ready");
    fake_ble_advance(CAP_BLE_OPERATION_MAX_MS);
    ok(link_status().end == CAP_BLE_LINK_END_TIMEOUT && fake_ble_disconnects() == 1, "discovery stalled: timeout");
    fake_ble_gatt_hold(false);

    thermometer();
    heard(THERMOMETER_ADDRESS, "ATC_1234");
    fake_ble_connect_answers(0, false);
    connection = cap_ble_connect(&pattern, NULL, 2000);
    ok(connection > 0 && link_status().state == CAP_BLE_LINK_CONNECTING, "a connect the stack has not answered");
    fake_ble_advance(2000 + 1000);
    ok(link_status().end == CAP_BLE_LINK_END_CONNECT_TIMEOUT && fake_ble_disconnects() == 1,
       "past its timeout and a second, it ends connect-timeout, the attempt cancelled");
    fake_ble_connect_answers(0, false);
    cap_ble_connect(&pattern, NULL, 2000);
    fake_ble_link_up(CAP_BLE_ERR_TIMEOUT, 0);
    ok(link_status().end == CAP_BLE_LINK_END_CONNECT_TIMEOUT, "the stack's own timeout: connect-timeout");
    fake_ble_connect_answers(0, false);
    cap_ble_connect(&pattern, NULL, 2000);
    fake_ble_link_up(0x23e, 0);
    ok(link_status().end == CAP_BLE_LINK_END_CONNECT_FAILED && link_status().stack_code == 0x23e,
       "a connect the stack failed: connect-failed with its code");
    ok(start(1000, -127, "scanner") > 0, "a scan again once the link is gone");
    end_any();
    ok(fake_ble_lock_depth() == 0, "every lock released");
}

static void pairing(void)
{
    int32_t connection = connected();
    ok(cap_ble_security_start(connection, "someone") == CAP_BLE_ERR_DENIED, "another owner may not start pairing");
    ok(cap_ble_security_start(connection + 1, "agent") == CAP_BLE_ERR_CONNECTION, "a stale connection id is refused");
    ok(!link_status().encrypted && link_status().security_error == 0, "not paired yet, and nothing has failed");
    ok(cap_ble_security_start(connection, "agent") == 0, "pairing begins on the stack's own say");
    fake_ble_security_changed(0);
    ok(link_status().encrypted && link_status().security_error == 0, "the stack's own ENC_CHANGE marks the link paired");
    fake_ble_security_changed(5);
    ok(!link_status().encrypted && link_status().security_error == 5, "a later failure un-pairs it and names why");
    fake_ble_security_answers(CAP_BLE_ERR_STACK);
    ok(cap_ble_security_start(connection, "agent") == CAP_BLE_ERR_STACK, "a stack refusal to even begin is answered as itself");
    cap_ble_disconnect(connection, "agent");
    ok(cap_ble_security_start(connection, "agent") == CAP_BLE_ERR_CONNECTION, "an ended link cannot be paired");
}

static int32_t connected_paired(void)
{
    thermometer();
    heard(THERMOMETER_ADDRESS, "ATC_1234");
    cap_ble_grant_t pattern = grant("ATC_*/181a,180f");
    return cap_ble_connect_paired(&pattern, NULL, 5000);
}

static void pairs_before_discovery(void)
{
    int32_t connection = connected_paired();
    cap_ble_link_status_t pairing = link_status();
    ok(connection > 0 && pairing.state == CAP_BLE_LINK_PAIRING && pairing.services == 0 && !pairing.encrypted,
       "cap_ble_connect_paired pairs before any discovery is attempted");
    fake_ble_security_changed(0);
    cap_ble_link_status_t ready = link_status();
    ok(ready.state == CAP_BLE_LINK_READY && ready.encrypted && ready.services > 0,
       "pairing succeeded, so discovery ran on its own and the link reached ready, encrypted");
    cap_ble_disconnect(connection, "agent");
}

static void refuses_a_peer_that_cannot_pair_before_discovery(void)
{
    int32_t connection = connected_paired();
    fake_ble_security_changed(5);
    cap_ble_link_status_t now = link_status();
    ok(now.state == CAP_BLE_LINK_ENDED && now.end == CAP_BLE_LINK_END_PAIRING && now.stack_code == 5 &&
           now.services == 0 && fake_ble_disconnects() == 1,
       "a peer that refuses to pair never reaches discovery; the link ends named, not silently");
    ok(cap_ble_security_start(connection, "agent") == CAP_BLE_ERR_CONNECTION, "and cannot be paired again");
}

static void a_stalled_pairing_times_out(void)
{
    connected_paired();
    fake_ble_advance(CAP_BLE_OPERATION_MAX_MS - 1);
    ok(link_status().state == CAP_BLE_LINK_PAIRING, "pairing may take up to 10 s, same as discovery");
    fake_ble_advance(1);
    ok(link_status().end == CAP_BLE_LINK_END_TIMEOUT && fake_ble_disconnects() == 1,
       "a pairing the stack never answers times out and drops the link, like a stalled discovery does");
}

static void a_plain_connect_never_pairs_first(void)
{
    int32_t connection = connected();
    ok(link_status().state != CAP_BLE_LINK_PAIRING, "cap_ble_connect's own callers are unchanged by connect_paired");
    cap_ble_disconnect(connection, "agent");
}

static void link_json(void)
{
    int32_t connection = connected();
    char out[CAP_BLE_LINK_JSON_MAX];
    cap_ble_link_status_t now = link_status();
    ok(cap_ble_link_json(&now, out, sizeof out) > 0 &&
           strstr(out, "\"state\":\"ready\",\"end\":\"\",\"stack_code\":0,\"address\":\"e1:22:33:44:55:66\","
                       "\"address_type\":\"random-static\",\"mtu\":23,"),
       "the connection's JSON");
    cap_ble_service_t services[3];
    cap_ble_characteristic_t found[4];
    cap_ble_services_read(connection, 0, services, 3);
    cap_ble_characteristics_read(connection, 0, found, 4);
    ok(cap_ble_service_json(&services[1], out, sizeof out) > 0 &&
           !strcmp(out, "{\"uuid\":\"181a\",\"name\":\"Environmental Sensing\",\"start_handle\":6,\"end_handle\":14,\"granted\":true}"),
       "a service's JSON");
    ok(cap_ble_characteristic_json(&found[0], &services[found[0].service], out, sizeof out) > 0 &&
           !strcmp(out, "{\"service\":\"181a\",\"uuid\":\"2a6e\",\"name\":\"Temperature\",\"handle\":8,"
                        "\"properties\":[\"read\",\"notify\"],\"subscribable\":true,\"subscribed\":\"off\"}"),
       "a characteristic's JSON");
    ok(cap_ble_characteristic_json(&found[2], &services[1], out, sizeof out) > 0 &&
           strstr(out, "\"uuid\":\"6e400002-b5a3-f393-e0a9-e50e24dcca9e\",\"name\":null"),
       "a vendor UUID in full, unnamed");
    cap_ble_operation_t largest = {.operation = INT32_MAX, .kind = CAP_BLE_OPERATION_READ, .state = CAP_BLE_OPERATION_DONE,
                                   .error = CAP_BLE_ERR_ENCRYPTION, .att_error = 0x0C, .handle = UINT16_MAX,
                                   .elapsed_ms = UINT32_MAX, .length = UINT16_MAX, .truncated = true};
    int32_t length = cap_ble_operation_json(&largest, out, sizeof out);
    ok(length > 0 && length < (int32_t) sizeof out && strstr(out, "\"insufficient-encryption-key-size\""),
       "the largest operation fits CAP_BLE_LINK_JSON_MAX");
    ok(cap_ble_operation_json(&largest, out, 16) == CAP_BLE_ERR_SIZE, "a short buffer is refused, not cut");
    cap_ble_link_status_t widest = {.connection = INT32_MAX, .state = CAP_BLE_LINK_ENDED,
                                    .end = CAP_BLE_LINK_END_DISCOVERY_FAILED, .stack_code = INT32_MIN,
                                    .address_type = CAP_BLE_ADDRESS_RANDOM, .mtu = UINT16_MAX, .elapsed_ms = UINT32_MAX,
                                    .services = UINT32_MAX, .services_unlisted = UINT32_MAX,
                                    .characteristics = UINT32_MAX, .characteristics_unlisted = UINT32_MAX,
                                    .notifications = UINT32_MAX, .notifications_dropped = UINT32_MAX,
                                    .notifications_unknown = UINT32_MAX, .head = UINT32_MAX, .operation = INT32_MAX,
                                    .operation_state = CAP_BLE_OPERATION_PENDING};
    ok(cap_ble_link_json(&widest, out, sizeof out) > 0, "the widest status fits CAP_BLE_LINK_JSON_MAX");
    cap_ble_disconnect(connection, "agent");
}

int main(void)
{
    refusals();
    and_ends(a_second_device(a_scan_runs()));
    every_way_a_scan_ends();
    what_is_kept_and_what_is_counted();
    scan_modes();
    an_active_scan();
    advertisements();
    a_mixed_advertisement();
    advertisements_that_do_not_read();
    names();
    json();
    grants();
    connect_refusals();
    connect_and_discover();
    pairing();
    pairs_before_discovery();
    refuses_a_peer_that_cannot_pair_before_discovery();
    a_stalled_pairing_times_out();
    a_plain_connect_never_pairs_first();
    discovered_characteristics();
    reads_and_writes();
    refused_by_the_peer();
    subscriptions();
    notification_pages();
    notification_overflow();
    link_lost();
    ends_by_reason();
    operation_timeout();
    connect_timeouts();
    link_json();
    printf("test_cap_ble: %d/%d passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
