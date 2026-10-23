/* @req PLG-109
 *
 * The `ble` capability's double, which is the capability over a mock radio.
 *
 * @double-uses-real plugin/caps/cap_ble/cap_ble.c
 *
 * cap_ble.c touches no radio, so it is compiled unchanged; this is only ble_backend.h's leaf: a clock a test moves,
 * a stack that begins at once, later or never, and what it hears. Not seen: the controller's duplicate filter, its
 * report timing, the host task.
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
enum { QUEUED_MAX = 4 };
static struct {
    uint8_t address[6], address_type, event_type, data[CAP_BLE_ADVERT_MAX], length;
    int8_t rssi;
} s_queued[QUEUED_MAX];
static size_t s_queued_count;

void fake_ble_reset(void)
{
    s_start_answer = 0;
    s_begins_at_start = true;
    s_allocation_fails = s_ends_at_start = false;
    s_starts = s_stops = s_lock_depth = 0;
    s_last_duration = 0;
    s_queued_count = 0;   /* the clock and the real table carry on, as on a panel */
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
int fake_ble_lock_depth(void) { return s_lock_depth; }

static int32_t start(uint32_t duration_ms)
{
    s_starts++;
    s_last_duration = duration_ms;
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

const cap_ble_backend_t *cap_ble_platform(void)
{
    static const cap_ble_backend_t backend = {start, stop, now_ms, allocate, lock, unlock};
    return &backend;
}
