/* @req OTA-3
 *
 * The unattended check's rhythm against a fake clock and a fake static page: the boot check, the hour, the
 * per-boot phase spread over 1,000 boots, the ETag answered by a 304, the back-off while the page is down, and the
 * passes that ask nothing: updates from the server or off, a managed panel, a hold.
 *
 *     cc -Wall -Wextra -Werror -o test_ota_rhythm test_ota_rhythm.c ../main/ota_rhythm.c -I../main
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ota_rhythm.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* The static host: an ETag per content, 304 to a matching If-None-Match, nothing at all while down. */
typedef struct {
    char etag[32];
    uint32_t down_from, down_until;     /* seconds of the fake clock; equal means never down */
    uint32_t bodies, unchanged;         /* replies served */
} page_t;

static int page_get(page_t *page, uint32_t now, const char *condition, const char **etag_out)
{
    *etag_out = NULL;
    if (now >= page->down_from && now < page->down_until) return -1;
    if (condition && !strcmp(condition, page->etag)) {
        page->unchanged++;
        return 304;
    }
    page->bodies++;
    *etag_out = page->etag;
    return 200;
}

#define CHECKS_MAX 64

typedef struct {
    uint32_t at[CHECKS_MAX];
    int status[CHECKS_MAX];
    int count;
} record_t;

/* What watch_task does with the module, the fake clock standing in for its wait; the manifest never names an update. */
static void run(page_t *page, uint32_t draw, uint32_t until, record_t *record)
{
    ota_rhythm_t rhythm;
    ota_rhythm_begin(&rhythm, draw);
    memset(record, 0, sizeof *record);
    for (uint32_t now = OTA_RHYTHM_BOOT_SECONDS; now < until && record->count < CHECKS_MAX;) {
        const char *condition = ota_rhythm_condition(&rhythm), *etag = NULL;
        int status = page_get(page, now, condition, &etag);
        ota_reply_t reply = ota_rhythm_reply(status, condition != NULL);
        if (reply == OTA_REPLY_READ) ota_rhythm_remember(&rhythm, etag);
        record->at[record->count] = now;
        record->status[record->count++] = status;
        now += ota_rhythm_next(&rhythm, reply == OTA_REPLY_FAILED ? OTA_CHECK_FAILED : OTA_CHECK_REACHED, false);
    }
}

static void boot_check_then_hourly(void)
{
    page_t page = {.etag = "\"6ad8e091-16d\""};
    record_t record;
    run(&page, 1234, 24 * 3600, &record);
    ok(record.at[0] == 60, "the first check is a minute after the network came up");
    ok(record.at[1] == 60 + 1 + 1234, "the second waits the boot's own phase");
    int hourly = 1;
    for (int index = 2; index < record.count; index++) hourly &= record.at[index] - record.at[index - 1] == 3600;
    ok(hourly, "after the phase, every check is an hour after the one before");
    ok(record.count == 24 || record.count == 25, "a day holds 24 or 25 checks, not 1,440");
    ok(page.bodies == 1, "an unchanged manifest is read once a boot");
    ok(page.unchanged == (uint32_t) record.count - 1, "every later check is a 304");
}

static void changed_manifest_is_read(void)
{
    page_t page = {.etag = "\"b-2\""};
    const char *etag = NULL;
    ota_rhythm_t rhythm;
    ota_rhythm_begin(&rhythm, 0);
    ota_rhythm_remember(&rhythm, "\"a-1\"");
    int status = page_get(&page, 0, ota_rhythm_condition(&rhythm), &etag);
    ok(status == 200 && page.bodies == 1, "a published change is answered with the body");
    ota_rhythm_remember(&rhythm, etag);
    ok(!strcmp(ota_rhythm_condition(&rhythm), "\"b-2\""), "and its ETag is the next condition");
}

static void replies(void)
{
    ok(ota_rhythm_reply(200, false) == OTA_REPLY_READ, "200 unconditional is read");
    ok(ota_rhythm_reply(200, true) == OTA_REPLY_READ, "200 to a condition is read");
    ok(ota_rhythm_reply(304, true) == OTA_REPLY_UNCHANGED, "304 to a condition is unchanged");
    ok(ota_rhythm_reply(304, false) == OTA_REPLY_FAILED, "304 to no condition is a failure");
    ok(ota_rhythm_reply(404, true) == OTA_REPLY_FAILED, "404 is a failure");
    ok(ota_rhythm_reply(-1, true) == OTA_REPLY_FAILED, "no connection is a failure");
}

static void remember_refuses(void)
{
    ota_rhythm_t rhythm;
    char longest[OTA_RHYTHM_ETAG_MAX + 1];
    ota_rhythm_begin(&rhythm, 0);
    ok(ota_rhythm_condition(&rhythm) == NULL, "a boot sends no condition");
    memset(longest, 'e', sizeof longest - 1);
    longest[OTA_RHYTHM_ETAG_MAX - 1] = 0;
    ota_rhythm_remember(&rhythm, longest);
    ok(ota_rhythm_condition(&rhythm) != NULL, "the longest ETag that fits is kept");
    longest[OTA_RHYTHM_ETAG_MAX - 1] = 'e';
    longest[OTA_RHYTHM_ETAG_MAX] = 0;
    ota_rhythm_remember(&rhythm, longest);
    ok(ota_rhythm_condition(&rhythm) == NULL, "one byte longer is not kept, and the old one goes");
    ota_rhythm_remember(&rhythm, "\"a\"\r\nX-Injected: 1");
    ok(ota_rhythm_condition(&rhythm) == NULL, "an ETag with a line break is not kept");
    ota_rhythm_remember(&rhythm, "");
    ok(ota_rhythm_condition(&rhythm) == NULL, "an empty ETag is not kept");
    ota_rhythm_remember(&rhythm, "\"a\"");
    ota_rhythm_remember(&rhythm, NULL);
    ok(ota_rhythm_condition(&rhythm) == NULL, "NULL forgets it");
}

static void backoff(void)
{
    page_t page = {.etag = "\"a\"", .down_from = 0, .down_until = 30 * 3600};
    record_t record;
    run(&page, 99, 40 * 3600, &record);
    static const uint32_t waits[] = {120, 240, 480, 960, 1920, 3840, 7680, 15360, 28800, 28800};
    int doubled = 1;
    for (int index = 0; index < 10; index++) doubled &= record.at[index + 1] - record.at[index] == waits[index];
    ok(doubled, "a page that is down: 2 minutes, doubling, at most 8 hours");
    int first_up = 0;
    while (first_up < record.count && record.status[first_up] != 200) first_up++;
    ok(first_up < record.count && record.at[first_up] >= 30 * 3600, "the page is read once it is back");
    ok(first_up + 1 < record.count && record.at[first_up + 1] - record.at[first_up] == 100,
       "reaching it again spends the phase that failures left unspent");
    ok(first_up + 2 < record.count && record.at[first_up + 2] - record.at[first_up + 1] == 3600,
       "then the hour again");

    ota_rhythm_t rhythm;
    ota_rhythm_begin(&rhythm, 0);
    ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false);
    ok(ota_rhythm_next(&rhythm, OTA_CHECK_SKIPPED, false) == OTA_RHYTHM_BOOT_SECONDS, "no network: look again in a minute");
    ok(rhythm.failures == 1, "and a skipped check is not a failure");
    for (int failure = 0; failure < 100; failure++) ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false);
    ok(ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false) == OTA_RHYTHM_RETRY_CEILING, "100 failures still wait 8 hours");
    ota_rhythm_next(&rhythm, OTA_CHECK_REACHED, false);
    ok(ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false) == OTA_RHYTHM_RETRY_SECONDS, "a reached page starts the back-off over");
    ok(ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, true) == OTA_RHYTHM_BOOT_SECONDS,
       "an image on probation retries a failure every minute");
    ok(ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false) == 4 * OTA_RHYTHM_RETRY_SECONDS,
       "and its failures still count once it is kept");
}

/* watch_pass's gate and the wait after it, for `days` with no route at all: requests sent, the shortest gap between
 * two, and the most sent in any one day after the first. */
typedef struct {
    uint32_t requests, shortest_gap, day_one, later_day_most;
} offline_t;

static offline_t offline_for(uint32_t days, bool from_site, bool managed, bool hold)
{
    offline_t seen = {.shortest_gap = UINT32_MAX};
    uint32_t last = 0, per_day[32] = {0};
    ota_rhythm_t rhythm;
    ota_rhythm_begin(&rhythm, 7);
    for (uint32_t now = OTA_RHYTHM_BOOT_SECONDS; now < days * 86400u;) {
        ota_check_t outcome = OTA_CHECK_SKIPPED;
        if (ota_rhythm_may_ask(from_site, false, managed, hold)) {   /* the route is down: every request fails */
            if (seen.requests && now - last < seen.shortest_gap) seen.shortest_gap = now - last;
            last = now;
            seen.requests++;
            per_day[now / 86400u]++;
            outcome = OTA_CHECK_FAILED;
        }
        now += ota_rhythm_next(&rhythm, outcome, false);
    }
    seen.day_one = per_day[0];
    for (uint32_t day = 1; day < days; day++) seen.later_day_most = per_day[day] > seen.later_day_most ? per_day[day] : seen.later_day_most;
    return seen;
}

static void offline_stays_quiet(void)
{
    offline_t week = offline_for(7, true, false, false);
    ok(week.day_one == 10, "a week with no route: the first day sends 10 requests");
    ok(week.later_day_most <= 3, "and every later day at most 3, one per 8 hours");
    ok(week.shortest_gap >= OTA_RHYTHM_RETRY_SECONDS, "no two requests are less than 2 minutes apart");
    ok(week.requests <= 30, "a week sends at most 30 requests, not one a minute");
    ok(offline_for(7, false, false, false).requests == 0, "with updates from the server or off, a week sends none");
    ok(offline_for(7, true, true, false).requests == 0, "a panel its server manages sends none");
    ok(offline_for(7, true, false, true).requests == 0, "a hold sends none");
    ok(ota_rhythm_may_ask(true, false, false, false), "from the site, unmanaged and not held, the check asks");
    ok(ota_rhythm_may_ask(false, true, false, false), "off with a person's own install to finish, it asks");
    ok(!ota_rhythm_may_ask(false, true, true, false) && !ota_rhythm_may_ask(false, true, false, true), "but not while managed or held");
}

/* 1,000 boots with a generator standing in for esp_random(): the phases cover the hour, a sixth in each ten minutes. */
static void phases_spread(void)
{
    uint32_t state = 2463534242u, bins[6] = {0}, smallest = OTA_RHYTHM_HOUR_SECONDS, largest = 0;
    for (int boot = 0; boot < 1000; boot++) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        ota_rhythm_t rhythm;
        ota_rhythm_begin(&rhythm, state);
        uint32_t phase = ota_rhythm_next(&rhythm, OTA_CHECK_REACHED, false);
        bins[(phase - 1) / 600]++;
        smallest = phase < smallest ? phase : smallest;
        largest = phase > largest ? phase : largest;
    }
    int even = 1;
    for (int bin = 0; bin < 6; bin++) even &= bins[bin] > 120 && bins[bin] < 215;
    ok(even, "each ten minutes of the hour holds 120..215 of 1,000 boots");
    ok(smallest >= 1 && largest <= OTA_RHYTHM_HOUR_SECONDS, "a phase is 1..3600 seconds");
    ok(largest - smallest > 3000, "the phases span the hour");
}

/* Settings up: the boot check and a probation never wait, a later check waits 5 times at most and then runs, so no state of
 * the panel keeps it from its updates; a person's check does not pass here at all. */
static void settings_wait_is_bounded(void)
{
    ota_rhythm_t rhythm;
    ota_rhythm_begin(&rhythm, 7);
    ok(!ota_rhythm_defer(&rhythm, true, false), "the boot check runs with Settings up");
    ota_rhythm_next(&rhythm, OTA_CHECK_FAILED, false);
    ok(!ota_rhythm_defer(&rhythm, true, false), "and so does its retry while the page was never reached");
    ota_rhythm_next(&rhythm, OTA_CHECK_REACHED, false);
    for (int round = 0; round < 2; round++) {
        for (unsigned wait = 0; wait < OTA_RHYTHM_DEFER_MAX; wait++) ok(ota_rhythm_defer(&rhythm, true, false), "a later check waits");
        ok(!ota_rhythm_defer(&rhythm, true, false), "then runs though Settings is still up");
    }
    ok(ota_rhythm_defer(&rhythm, true, false), "waits");
    ok(!ota_rhythm_defer(&rhythm, false, false), "and runs once Settings closed");
    ok(!ota_rhythm_defer(&rhythm, true, true), "probation never waits");
}

int main(void)
{
    boot_check_then_hourly();
    changed_manifest_is_read();
    replies();
    remember_refuses();
    backoff();
    offline_stays_quiet();
    phases_spread();
    settings_wait_is_bounded();
    printf("test_ota_rhythm: %d/%d passed\n", checks - fails, checks);
    return fails != 0;
}
