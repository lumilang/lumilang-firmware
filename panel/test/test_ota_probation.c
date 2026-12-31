/* @req OTA-4 @req OTA-2 @req PWR-5 @req OTA-20 @req OTA-21 @req OTA-23
 *
 *     cc -Wall -Wextra -Werror -o test_ota_probation test_ota_probation.c ../main/ota_probation.c -I../main -I../../plugin/host/shim
 *
 * The rule on a fake clock, then a two-slot board driven through installs, probation, rollbacks and a power cut at
 * every step, in the order panel_ota.c and main.c take them: the try is counted in NVS once the download is whole, before
 * the image boots. Last, the restarts into a boot that only receives an update.
 */
#include <stdio.h>
#include <string.h>

#include "ota_probation.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#define SECOND 1000u
#define MINUTE (60u * SECOND)

static void verdicts(void)
{
    ok(ota_probation_verdict(MINUTE - 1, true, true, false, true) == OTA_PROBATION_WAIT, "an answer in the first minute waits for it");
    ok(ota_probation_verdict(MINUTE, true, true, false, true) == OTA_PROBATION_CONFIRM, "the origin answered and a minute ran: kept");
    ok(ota_probation_verdict(MINUTE, false, false, false, true) == OTA_PROBATION_CONFIRM, "no credentials: nothing to answer with, kept");
    ok(ota_probation_verdict(MINUTE, true, false, false, true) == OTA_PROBATION_WAIT, "an address alone is not an answer");
    ok(ota_probation_verdict(10 * MINUTE - 1, true, false, false, true) == OTA_PROBATION_WAIT, "no answer yet, before the deadline: wait");
    ok(ota_probation_verdict(10 * MINUTE, true, false, false, true) == OTA_PROBATION_ROLL_BACK, "no answer at ten minutes: rolled back");
    ok(ota_probation_verdict(10 * MINUTE - 1, true, true, false, true) == OTA_PROBATION_CONFIRM, "an answer at the last second still keeps it");
    ok(ota_probation_verdict(UINT32_MAX, true, true, false, true) == OTA_PROBATION_CONFIRM, "an answer always outranks the deadline");
    ok(ota_probation_verdict(MINUTE - 1, true, true, true, false) == OTA_PROBATION_WAIT, "a display that did not start waits for the minute too");
    ok(ota_probation_verdict(MINUTE, true, true, true, false) == OTA_PROBATION_ROLL_BACK, "a display that did not start is rolled back, whatever answered");
    ok(ota_probation_verdict(MINUTE, false, false, false, false) == OTA_PROBATION_ROLL_BACK, "...and with no credentials");
    /* OTA-20: the store answers 404 or nothing, a broker session was accepted */
    ok(ota_probation_verdict(MINUTE - 1, true, false, true, true) == OTA_PROBATION_WAIT, "a broker session in the first minute waits for the minute");
    ok(ota_probation_verdict(MINUTE, true, false, true, true) == OTA_PROBATION_CONFIRM, "no store answer, a broker session and a minute: kept");
    ok(ota_probation_verdict(10 * MINUTE, true, false, true, true) == OTA_PROBATION_CONFIRM, "a broker session outranks the deadline too");
    ok(ota_probation_verdict(20 * SECOND, true, false, false, true) == OTA_PROBATION_WAIT, "a reset at 20 s with no network is still a rollback");
}

static void who_decides(void)
{
    ok(ota_handover_keeps(true, false, true) && ota_handover_keeps(true, false, false), "installed at a cable: kept at a pass, its display started or not");
    ok(ota_handover_keeps(true, true, false), "...a sleeper without its display too");
    ok(!ota_handover_keeps(true, true, true) && ota_wake_decides(true, true), "a sleeper with its display decides at the end of its wake");
    ok(!ota_handover_keeps(false, false, true) && !ota_handover_keeps(false, true, false), "an update is never kept as an install at a cable");
    ok(!ota_wake_decides(true, false) && !ota_wake_decides(false, true), "a sleeper without its display goes by the minute, like a panel that stays awake");
}

static void crashes(void)
{
    ok(ota_crashes_after(0, ESP_RST_PANIC) == 1 && ota_crashes_after(1, ESP_RST_INT_WDT) == 2 && ota_crashes_after(2, ESP_RST_TASK_WDT) == 3
       && ota_crashes_after(0, ESP_RST_WDT) == 1, "a panic or a watchdog adds one");
    ok(ota_crashes_after(2, ESP_RST_SW) == 2 && ota_crashes_after(2, ESP_RST_POWERON) == 2, "a restart or a power cycle leaves the count as it was");
    uint8_t count = 0;
    for (int boot = 0; boot < OTA_CRASHES_MAX; boot++) count = ota_crashes_after(count, ESP_RST_BROWNOUT);
    ok(count == 0 && !ota_crash_loop(count), "brownouts in a row are the supply's: a weak one never ends a good release");
    ok(ota_crashes_after(UINT8_MAX, ESP_RST_PANIC) == UINT8_MAX, "the count stops at its ceiling");
    ok(!ota_crash_loop(OTA_CRASHES_MAX - 1) && ota_crash_loop(OTA_CRASHES_MAX), "the third crash in a row ends the image");
}

static void tries(void)
{
    ok(ota_tries_after("", 0, "1.2") == 1, "a version never tried starts at one");
    ok(ota_tries_after("1.1", 3, "1.2") == 1, "another version starts again at one");
    ok(ota_tries_after("1.2", 2, "1.2") == 3, "the same version counts on");
    ok(ota_tries_after("1.2", UINT8_MAX, "1.2") == UINT8_MAX, "the count stops at its ceiling");
    ok(!ota_tries_spent(OTA_TRIES_MAX), "the third try is still made");
    ok(ota_tries_spent(OTA_TRIES_MAX + 1), "a fourth is refused");
}

/* ------------------------------------------------------------ a two-slot board */

typedef struct {
    char running[16], other[16];   /* the slots: the bootloader boots `other` when `running` is rolled back */
    int pending;                   /* the running slot is on probation */
    char tried[16], refused[16];   /* NVS */
    unsigned char count;
    int downloads;
} board_t;

typedef enum { CUT_NONE, CUT_DOWNLOAD, CUT_PROBATION } cut_t;

static void boot_fresh(board_t *board, const char *version)
{
    memset(board, 0, sizeof *board);
    snprintf(board->running, sizeof board->running, "%s", version);
}

/* One watch pass seeing `published`; returns 1 when the image was written and booted. */
static int watch_pass(board_t *board, const char *published, int cut_download)
{
    if (!strcmp(published, board->running) || !strcmp(published, board->refused)) return 0;
    if (ota_tries_spent(ota_tries_after(board->tried, board->count, published))) {
        snprintf(board->refused, sizeof board->refused, "%s", published);
        return 0;
    }
    board->downloads++;
    if (cut_download) return 0;   /* the power or the store went mid-download: nothing was touched, no try spent */
    board->count = ota_tries_after(board->tried, board->count, published);
    snprintf(board->tried, sizeof board->tried, "%s", published);
    snprintf(board->other, sizeof board->other, "%s", board->running);
    snprintf(board->running, sizeof board->running, "%s", published);
    board->pending = 1;
    return 1;
}

static void bootloader_returns(board_t *board)
{
    snprintf(board->running, sizeof board->running, "%s", board->other);
    board->pending = 0;
}

/* The UI loop on probation, second by second; the origin first answers at `answers_ms` (never: UINT32_MAX). A power
 * cut at `cut_ms` resets the board on probation, which the bootloader treats as a rollback. */
static void probation(board_t *board, uint32_t answers_ms, uint32_t cut_ms)
{
    for (uint32_t now = 0; board->pending && now <= 30 * MINUTE; now += SECOND) {   /* bounded: a mutant may never decide */
        if (now >= cut_ms) {
            bootloader_returns(board);
            return;
        }
        ota_probation_t verdict = ota_probation_verdict(now, true, now >= answers_ms, false, true);
        if (verdict == OTA_PROBATION_CONFIRM) {
            board->pending = 0;
            board->tried[0] = 0;
            board->count = 0;
        } else if (verdict == OTA_PROBATION_ROLL_BACK) {
            bootloader_returns(board);
        }
    }
}

/* A release whose origin answers 65 s in, with one power cut at `cut_ms` of its first probation. */
static void good_release_survives_a_cut_at(uint32_t cut_ms, cut_t where)
{
    board_t board;
    boot_fresh(&board, "1.0");
    if (where == CUT_DOWNLOAD) {
        ok(!watch_pass(&board, "2.0", 1), "a cut download boots nothing new");
        ok(!strcmp(board.running, "1.0") && !board.pending, "and the running image is the old one, confirmed");
    }
    for (int pass = 0; pass < 5 && strcmp(board.running, "2.0"); pass++) {
        if (watch_pass(&board, "2.0", 0)) {
            probation(&board, 65 * SECOND, where == CUT_PROBATION && pass == 0 ? cut_ms : UINT32_MAX);
        }
    }
    char what[120];
    snprintf(what, sizeof what, "a good release survives a power cut at %s %u s", where == CUT_DOWNLOAD ? "the download," :
             "probation", (unsigned) (cut_ms / SECOND));
    ok(!strcmp(board.running, "2.0") && !board.pending && !board.refused[0] && !board.count, what);
}

static void power_cut_at_each_step(void)
{
    good_release_survives_a_cut_at(0, CUT_DOWNLOAD);
    for (uint32_t cut = 0; cut <= 70 * SECOND; cut += SECOND) good_release_survives_a_cut_at(cut, CUT_PROBATION);
}

static void dark_release_is_refused_after_three_tries(void)
{
    board_t board;
    boot_fresh(&board, "1.0");
    int booted = 0;
    for (int pass = 0; pass < 10; pass++) {
        if (watch_pass(&board, "2.0", 0)) {
            booted++;
            ok(!board.refused[0], "a rollback alone refuses nothing");
            probation(&board, UINT32_MAX, UINT32_MAX);
            ok(!strcmp(board.running, "1.0") && !board.pending, "never answered: back on the old image at the deadline");
        }
    }
    ok(booted == OTA_TRIES_MAX && board.downloads == OTA_TRIES_MAX, "it was tried three times, no more");
    ok(!strcmp(board.refused, "2.0"), "then refused, and the refusal is in NVS");
    ok(!watch_pass(&board, "2.0", 0) && board.downloads == OTA_TRIES_MAX, "a refused version is not fetched again");
    ok(watch_pass(&board, "2.1", 0) && board.count == 1, "the next release starts with three tries of its own");
}

static void cut_downloads_cost_no_try(void)
{
    board_t board;
    boot_fresh(&board, "1.0");
    for (int pass = 0; pass < 3 * OTA_TRIES_MAX; pass++) watch_pass(&board, "2.0", 1);
    ok(!board.refused[0] && !board.count, "downloads that never finished spend no try");
    ok(watch_pass(&board, "2.0", 0) && board.count == 1, "so the version still installs once the store serves it");
}

/* @req OTA-23 */
static void receive_restarts(void)
{
    ota_receive_t kept;
    memset(&kept, 0xa5, sizeof kept);   /* RTC memory at power-on */
    ok(!ota_receive_boot(&kept), "a power-on starts every app");
    ok(ota_receive_restart(&kept, "2.0") && ota_receive_boot(&kept), "a failed transfer restarts into a boot that only receives");
    ok(!ota_receive_boot(&kept), "the mark goes as it is read: the next reset starts every app");
    ok(ota_receive_restart(&kept, "2.0") && ota_receive_boot(&kept), "the version gets a second restart");
    ok(!ota_receive_restart(&kept, "2.0") && !ota_receive_boot(&kept), "and no third until a power-on");
    ok(ota_receive_restart(&kept, "2.1") && ota_receive_boot(&kept), "a newer version has restarts of its own");
    ok(ota_receive_restart(&kept, "2.0") && ota_receive_boot(&kept), "versions taking turns start afresh, up to four restarts");
    ok(!ota_receive_restart(&kept, "2.1") && !ota_receive_boot(&kept), "and no fifth since power-on, whatever the version");
    kept.magic ^= 1;
    ok(!ota_receive_boot(&kept) && ota_receive_restart(&kept, "2.0"), "a power-on gives every version its restarts back");
}

int main(void)
{
    verdicts();
    who_decides();
    tries();
    crashes();
    power_cut_at_each_step();
    dark_release_is_refused_after_three_tries();
    cut_downloads_cost_no_try();
    receive_restarts();
    printf("test_ota_probation: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
