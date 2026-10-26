/* @req PLG-113
 *
 * The relay's capture ring, over nothing but itself: every appended frame reads back in order by cursor, a
 * ring past its bound overwrites its oldest and counts it, never drops it untraced.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_ble_mitm_capture test_cap_ble_mitm_capture.c \
 *        ../caps/cap_ble/cap_ble_mitm_capture.c -I../caps/cap_ble/include
 */
#include <stdio.h>
#include <string.h>

#include "cap_ble_mitm_capture.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void appends_and_reads_back_in_order(void)
{
    cap_ble_mitm_capture_t capture;
    cap_ble_mitm_capture_reset(&capture);
    cap_ble_mitm_capture_append(&capture, CAP_BLE_MITM_CAPTURE_PHONE_WRITE, 0, 1000, (const uint8_t[]) {0x01}, 1);
    cap_ble_mitm_capture_append(&capture, CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY, 1, 1010, (const uint8_t[]) {0x02, 0x03}, 2);
    cap_ble_mitm_capture_frame_t frames[4];
    uint32_t next;
    size_t count = cap_ble_mitm_capture_read(&capture, 0, frames, 4, &next);
    ok(count == 2 && frames[0].sequence == 1 && frames[0].direction == CAP_BLE_MITM_CAPTURE_PHONE_WRITE &&
           frames[0].mirror_index == 0 && frames[0].at_ms == 1000 && frames[0].length == 1 &&
           frames[0].value[0] == 0x01 && frames[1].sequence == 2 &&
           frames[1].direction == CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY && frames[1].length == 2 &&
           !memcmp(frames[1].value, (const uint8_t[]) {0x02, 0x03}, 2) && next == 2 && capture.dropped == 0,
       "two appended frames read back in order, each its own direction, index, clock and value");
    size_t none = cap_ble_mitm_capture_read(&capture, next, frames, 4, &next);
    ok(none == 0 && next == 2, "a cursor at the head reads nothing new");
}

static void a_full_ring_overwrites_its_oldest_and_counts_it(void)
{
    cap_ble_mitm_capture_t capture;
    cap_ble_mitm_capture_reset(&capture);
    for (uint32_t index = 0; index < CAP_BLE_MITM_CAPTURE_MAX + 3; index++)
        cap_ble_mitm_capture_append(&capture, CAP_BLE_MITM_CAPTURE_PHONE_READ, (uint8_t) index, index, NULL, 0);
    cap_ble_mitm_capture_frame_t frames[CAP_BLE_MITM_CAPTURE_MAX];
    uint32_t next;
    size_t count = cap_ble_mitm_capture_read(&capture, 0, frames, CAP_BLE_MITM_CAPTURE_MAX, &next);
    ok(capture.dropped == 3 && count == CAP_BLE_MITM_CAPTURE_MAX &&
           frames[0].sequence == 4 &&   /* the oldest of 3-past-the-bound appends still kept */
           frames[count - 1].sequence == CAP_BLE_MITM_CAPTURE_MAX + 3,
       "three frames past the bound overwrite the three oldest, counted in dropped, never silently");
}

static void a_value_past_the_bound_is_kept_and_marked_truncated(void)
{
    cap_ble_mitm_capture_t capture;
    cap_ble_mitm_capture_reset(&capture);
    uint8_t big[CAP_BLE_VALUE_MAX + 5];
    memset(big, 0x5a, sizeof big);
    cap_ble_mitm_capture_append(&capture, CAP_BLE_MITM_CAPTURE_PHONE_WRITE, 0, 1, big, sizeof big);
    cap_ble_mitm_capture_frame_t frame;
    uint32_t next;
    size_t count = cap_ble_mitm_capture_read(&capture, 0, &frame, 1, &next);
    ok(count == 1 && frame.length == sizeof big && frame.truncated, "a value past the bound is kept, length whole, truncated named");
}

static void direction_names(void)
{
    ok(!strcmp(cap_ble_mitm_capture_direction_name(CAP_BLE_MITM_CAPTURE_PHONE_WRITE), "phone-write") &&
           !strcmp(cap_ble_mitm_capture_direction_name(CAP_BLE_MITM_CAPTURE_PHONE_READ), "phone-read") &&
           !strcmp(cap_ble_mitm_capture_direction_name(CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY), "peripheral-notify") &&
           !strcmp(cap_ble_mitm_capture_direction_name(0), ""),
       "every direction, and an unknown one, is named");
}

int main(void)
{
    appends_and_reads_back_in_order();
    a_full_ring_overwrites_its_oldest_and_counts_it();
    a_value_past_the_bound_is_kept_and_marked_truncated();
    direction_names();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
