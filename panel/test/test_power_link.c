/* @req PWR-2
 *
 *     cc -Wall -Wextra -Werror -o test_power_link test_power_link.c ../main/power_link.c ../main/power_state.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "power_link.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void frame_hash(void)
{
    uint8_t frame[64];
    memset(frame, 0xff, sizeof frame);
    uint32_t white = power_frame_hash(frame, sizeof frame);
    ok(white == power_frame_hash(frame, sizeof frame), "a frame hashes the same twice");
    frame[63] ^= 0x01;
    ok(white != power_frame_hash(frame, sizeof frame), "one pixel changes the hash");
    ok(power_frame_hash(frame, 0) == 2166136261u, "an empty frame is the basis");
    ok(power_frame_hash((const uint8_t *) "a", 1) == 0xE40C292Cu, "it is FNV-1a, a published value");
    ok(power_frame_hash(frame, 32) != power_frame_hash(frame, 33), "a longer frame is another frame");
}

static void wifi_hint(void)
{
    power_record_t record;
    power_record_reset(&record);
    uint8_t access_point[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60 }, got[6];
    uint8_t channel = 0;
    ok(!power_wifi_hint(&record, got, &channel), "a fresh record holds no hint");
    power_wifi_remember(&record, access_point, 11);
    ok(power_record_valid(&record), "remembering keeps the record valid");
    ok(power_wifi_hint(&record, got, &channel) && channel == 11 && !memcmp(got, access_point, 6), "the hint reads back");
    power_wifi_forget(&record);
    ok(power_record_valid(&record) && !power_wifi_hint(&record, got, &channel), "forgotten, and still valid");
    ok(POWER_WIFI_TRIES_MAX == 2, "one join with the hint, one scan");
}

static void link_settles(void)
{
    power_link_t link;
    memset(&link, 0, sizeof link);
    ok(!power_link_settled(&link, 100000), "a link that never came up is not settled");
    power_link_note(&link, POWER_LINK_UP, 1000);
    ok(!power_link_settled(&link, 9000), "up but not subscribed is not settled");
    power_link_note(&link, POWER_LINK_SUBSCRIBED, 1500);
    ok(!power_link_settled(&link, 1500 + POWER_LINK_QUIET_MS - 1), "the retained replay may still be coming");
    power_link_note(&link, POWER_LINK_MESSAGE, 2000);
    ok(!power_link_settled(&link, 2000 + POWER_LINK_QUIET_MS - 1), "a message restarts the quiet");
    ok(power_link_settled(&link, 2000 + POWER_LINK_QUIET_MS), "quiet long enough: settled");
    power_link_note(&link, POWER_LINK_UP, 5000);
    ok(!power_link_settled(&link, 99999), "a new session must subscribe again");
    power_link_note(&link, POWER_LINK_SUBSCRIBED, 5100);
    ok(power_link_settled(&link, 5100 + POWER_LINK_QUIET_MS), "and then settles again");
    ok(power_link_settled(&link, 0xFFFFFFFFu) , "a counter that has gone on a long time still settles");
}

int main(void)
{
    frame_hash();
    wifi_hint();
    link_settles();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
