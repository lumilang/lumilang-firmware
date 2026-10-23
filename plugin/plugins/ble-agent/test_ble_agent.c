/* @req PLG-109
 *
 * BLESCAN as an agent drives it: lines in through the real cap_control, a scan on the real cap_ble over the mock
 * radio, JSON lines out. Every answer is one object an agent can parse; every refusal names its code and the fix.
 *
 *     python3 plugin/host/harness.py test ble-agent
 */
#include <stdlib.h>
#include <string.h>

#include "cap_ble.h"
#include "fakes.h"
#include "hostplug.h"

extern const plug_api_t ble_agent_api;

static char *s_said;

/* `line` fed to the channel, and everything the plugin printed for it kept in s_said. */
static bool feed(const char *line)
{
    free(s_said);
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
    hp_check(feed("BLESCAN") && said("@@ERR BLESCAN usage: START"), "a bare verb answers its usage");
    hp_check(!feed("BLESCANNER"), "a longer word is not claimed");
}

static void a_scan_starts(void)
{
    hp_check(feed("BLESCAN START 5000 -90") && said("\"scan\":1,\"state\":\"running\"") &&
                 said("\"duration_ms\":5000") && said("\"min_rssi\":-90"),
             "START answers the running scan, its duration and floor (%s)", s_said);
    hp_check(feed("BLESCAN START 1000") && said("@@ERR BLESCAN busy: a scan runs"), "a second START is BUSY");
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

    hp_check(feed("BLESCAN START 2000") && said("\"scan\":2"), "a new scan after the end");
    ble_agent_api.stop();
    hp_check(feed("BLESCAN STATUS") && said("\"end\":\"stopped\""), "the agent stopping stops its scan");
    fake_ble_start_answers(CAP_BLE_ERR_NO_RADIO, true);
    hp_check(feed("BLESCAN START 2000") && said("@@ERR BLESCAN no-radio: the BLE stack would not start"),
             "a radio that will not start is said so");
    hp_check(feed("BLESCAN STATUS") && said("\"end\":\"no-start\",\"stack_code\":-2"),
             "and the status names the scan that never began");
}

int main(void)
{
    hp_boot();
    refusals();
    a_scan_starts();
    a_scan_read_by_cursor();
    endings();
    free(s_said);
    return hp_done("ble-agent");
}
