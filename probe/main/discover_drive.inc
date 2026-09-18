#pragma once
#ifndef DISCOVER_AMALGAMATION
#error "discover_drive.inc is a part of the discover.c amalgamation, not a translation unit on its own"
#endif

static int s_drive_cap = DRIVE_MAX;
static const char *s_drive_why = "backlight test";

/* ---- stage: find the backlight ----------------------------------------- */

/*
 * The backlight is the right first test and the numbers say so. It is one
 * pin, so it is safe; it is observable independently of pixels, so a glow
 * proves it even when the data bus is wrong; and across the corpus it sits on
 * 29 distinct pins, so knowing which one cuts 159 candidate wirings to a
 * median of 3.
 *
 * One pin at a time would cost 9.4 questions on average and 29 at worst.
 * Splitting the set in half each time costs about five, because "did anything
 * glow" answers for a whole group at once - the one place here where a
 * question can be made to carry more than one bit.
 */
/* Blink the group while the question is on screen, rather than holding a
 * level and asking whether it changed.
 *
 * "Is it lit?" makes the operator hold a baseline in their head while reading
 * a question, and the baseline changes between the two - which is how a run
 * answered "no" to the group that contained the right pin, because by the
 * time the question arrived the panel was dark again and there was no option
 * that said so. "Is it blinking?" needs no memory and is true at every
 * instant it is true. */
static struct { int pins[MAX_BL]; int n, level; volatile bool run; } s_blink;
static TaskHandle_t s_blink_task;

static void drive_group(const int *pins, int n, int level);
static void release_group(const int *pins, int n);
static void announce(const char *what, const int *pins, int n, int level);
static void announce_pull(const char *what, const int *up, int n_up,
                          const int *dn, int n_dn, int drove_up,
                          int drove_dn, int period_ms);

/* Half a blink period, and how finely the task checks whether it should stop.
 *
 * Two numbers because they answer to different things - the period is what
 * the eye needs, the tick is what blink_stop() needs. Sleeping a whole period
 * in one vTaskDelay let the stop time out while the task was still alive, and
 * the next blink_start() then refuses, which is a question asked about
 * nothing. */
#define BLINK_HALF_MS  400
#define BLINK_TICK_MS   20
/* Generous, because it is only ever spent when something has actually gone
 * wrong: the ordinary stop returns inside one tick. */
#define BLINK_STOP_MS 2000

static void blink_task(void *arg)
{
    (void) arg;
    bool on = false;
    while (s_blink.run) {
        on = !on;
        if (on) {
            drive_group(s_blink.pins, s_blink.n, s_blink.level);
        } else {
            release_group(s_blink.pins, s_blink.n);
        }
        for (int i = 0; i < BLINK_HALF_MS / BLINK_TICK_MS && s_blink.run; i++) {
            vTaskDelay(pdMS_TO_TICKS(BLINK_TICK_MS));
        }
    }
    release_group(s_blink.pins, s_blink.n);
    s_blink_task = NULL;
    vTaskDelete(NULL);
}

/* True when the group is now being driven and has been announced.
 *
 * A false return is the whole point: every caller asks a human what the panel
 * just did, and there is no honest question to ask when nothing moved. It is
 * reported rather than silently swallowed because the swallow is what shipped
 * - see pl_bisect_undriven() in logic.h for the run it cost. */
static bool blink_start(const int *pins, int n, int level)
{
    if (probe_safe_mode()) {
        return false;
    }
    if (s_blink_task) {
        return false;
    }
    for (int i = 0; i < n && i < MAX_BL; i++) {
        s_blink.pins[i] = pins[i];
    }
    s_blink.n = (n > MAX_BL) ? MAX_BL : n;
    s_blink.level = level;
    s_blink.run = true;
    /* Once, here - not on every edge. The blink toggles two and a half times
     * a second, and announcing each one buried the question under a scrolling
     * log while it was being read. */
    announce(s_drive_why, pins, n, level);
    if (xTaskCreate(blink_task, "probe_blink", 2560, NULL, 3, &s_blink_task)
            != pdPASS) {
        /* The announcement has already gone out, so the release has to as
         * well: a "driving" line with no "released" after it is what a
         * transcript reads as a pin still being held. */
        s_blink_task = NULL;
        s_blink.run = false;
        release_group(pins, n);
        probe_emitf("{\"t\":\"released\"}");
        return false;
    }
    return true;
}

/* True when the pins are provably back in the probe's hands. */
static bool blink_stop(void)
{
    s_blink.run = false;
    probe_emitf("{\"t\":\"released\"}");
    for (int i = 0; i < BLINK_STOP_MS / 10 && s_blink_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_blink_task == NULL;
}

/* ---- the same idea, one order of magnitude cheaper ---------------------
 *
 * The backlight blink drives a group and releases it. This alternates a *pull*
 * on two groups in antiphase, and the difference in what it costs the board is
 * the whole reason the rgb path can afford it: a pull is an input with a
 * ~45 kOhm resistor to a rail, about 73 uA, no output driver anywhere. It
 * cannot contend with anything, so the DRIVE_MAX cap that bounds the blink has
 * nothing to bound here.
 *
 * It exists because of a trap that would otherwise make the four-pin test
 * useless. The sixteen colour lines are not driven during it, and undriven
 * panel inputs may settle at a stable low - which paints a uniformly black
 * screen, indistinguishable from a panel that is not scanning at all, which is
 * the exact question being asked. A panel with no signal also commonly shows a
 * bright white screen, so a static "is it white" test would call a dead panel
 * alive. Neither failure announces itself.
 *
 * A change cannot be faked by either. One byte of the bus is pulled up while
 * the other is pulled down, and they swap: a panel that is scanning shows two
 * alternating colours, and a panel that is not shows whatever it was showing
 * before, because nothing is clocking anything into it. Splitting at the byte
 * rather than at random is what makes the two phases 0x00FF and 0xFF00 - in
 * RGB565 a saturated blue against a yellow - so the observation is a hue and
 * not a brightness, and a backlight cannot change a hue. */
#define MAX_PULL 24

static struct {
    int lo[MAX_PULL], hi[MAX_PULL];
    int n_lo, n_hi;
    /* Index into each side of the one line that is driven rather than pulled,
     * or -1 while the pull alone is being trusted. See escalate(). */
    int drive_lo, drive_hi;
    volatile bool run;
} s_pull;
static TaskHandle_t s_pull_task;

static void pull_group(const int *pins, int n, int driven, bool up)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])
            || probe_pin_struck(pins[i])) {
            continue;
        }
        if (i == driven) {
            /* Already proved it follows a 5 mA drive, when escalate() chose
             * it. So this is a level change on a pin that is still an output:
             * no reconfiguration, no re-check, and nothing that could start a
             * contest in the middle of an open question. */
            gpio_set_level(pins[i], up ? 1 : 0);
            continue;
        }
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << pins[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en   = up ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = up ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
        };
        gpio_config(&cfg);
    }
}

static void pull_release(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])) {
            continue;
        }
        gpio_config_t cfg = {.pin_bit_mask = 1ULL << pins[i],
                             .mode = GPIO_MODE_INPUT};
        gpio_config(&cfg);
    }
}

static void pull_task(void *arg)
{
    (void) arg;
    bool phase = false;
    while (s_pull.run) {
        phase = !phase;
        pull_group(s_pull.lo, s_pull.n_lo, s_pull.drive_lo, phase);
        pull_group(s_pull.hi, s_pull.n_hi, s_pull.drive_hi, !phase);
        vTaskDelay(pdMS_TO_TICKS(450));
    }
    /* Releases the driven line too: pull_release() puts every pin back to a
     * plain input, which is what a driven one needs even more than a pulled
     * one. */
    pull_release(s_pull.lo, s_pull.n_lo);
    pull_release(s_pull.hi, s_pull.n_hi);
    s_pull_task = NULL;
    vTaskDelete(NULL);
}

static void pull_start(const int *lo, int n_lo, const int *hi, int n_hi,
                       int drive_lo, int drive_hi)
{
    if (s_pull_task) {
        return;
    }
    s_pull.drive_lo = drive_lo;
    s_pull.drive_hi = drive_hi;
    s_pull.n_lo = (n_lo > MAX_PULL) ? MAX_PULL : n_lo;
    s_pull.n_hi = (n_hi > MAX_PULL) ? MAX_PULL : n_hi;
    for (int i = 0; i < s_pull.n_lo; i++) { s_pull.lo[i] = lo[i]; }
    for (int i = 0; i < s_pull.n_hi; i++) { s_pull.hi[i] = hi[i]; }
    announce_pull("colour lines, so a scanning panel changes and a dead one "
                  "cannot", s_pull.lo, s_pull.n_lo, s_pull.hi, s_pull.n_hi,
                  drive_lo >= 0 ? s_pull.lo[drive_lo] : -1,
                  drive_hi >= 0 ? s_pull.hi[drive_hi] : -1, 900);
    s_pull.run = true;
    xTaskCreate(pull_task, "probe_pull", 2560, NULL, 3, &s_pull_task);
}

static void pull_stop(void)
{
    s_pull.run = false;
    for (int i = 0; i < 60 && s_pull_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    probe_emitf("{\"t\":\"released\",\"what\":\"colour-line pulls\"}");
}

/* Announce what is about to be driven, as data rather than prose, so a
 * viewer can show it and a log can be read back. */
static void pin_list(char *out, size_t n_out, const int *pins, int n)
{
    out[0] = '\0';
    for (int i = 0; i < n && strlen(out) < n_out - 8; i++) {
        char one[8];
        snprintf(one, sizeof(one), "%s%d", i ? "," : "", pins[i]);
        strlcat(out, one, n_out);
    }
}

/* What is being done to a pin, in enough detail to be drawn.
 *
 * "driving 5" is not a fact an operator can act on, because this firmware has
 * two ways of moving a pin and they are three orders of magnitude apart. A
 * push-pull output at the weakest drive strength sources about 5 mA and can
 * contend with something; an internal pull is an input with a ~45 kOhm
 * resistor to a rail, about 73 uA, and cannot contend with anything. One of
 * them needs the operator's consent and the other does not, and a page that
 * shows them the same way has thrown that distinction away. So the method,
 * its impedance and its current go on the wire next to the pin numbers.
 *
 * 45 kOhm is the datasheet typical for the internal pull, not a measurement.
 * It is stated as a round number for the same reason the current is: what
 * matters here is which side of "can this fight something" it falls on. */
static void announce(const char *what, const int *pins, int n, int level)
{
    char list[128];
    pin_list(list, sizeof(list), pins, n);
    probe_emitf("{\"t\":\"driving\",\"pins\":[%s],\"level\":%d,"
                "\"how\":\"drive\",\"ma\":5,\"checked\":true,\"why\":\"%s\","
                "\"msg\":\"driving %s %s with about 5 mA - the weakest drive "
                "this silicon has - and reading each pad back to check it went "
                "there\"}",
                list, level, what, list, level ? "high" : "low");
}

/* The pull arrangement, which alternates for as long as a question is open.
 * Emitted once rather than twice a second: the swap is in period_ms, and a
 * viewer that wants to animate it has everything it needs without the log
 * filling up with it. */
static void announce_pull(const char *what, const int *up, int n_up,
                          const int *dn, int n_dn, int drove_up, int drove_dn,
                          int period_ms)
{
    char lu[128], ld[128], drv[24] = "";
    pin_list(lu, sizeof(lu), up, n_up);
    pin_list(ld, sizeof(ld), dn, n_dn);
    if (drove_up >= 0 && drove_dn >= 0) {
        snprintf(drv, sizeof(drv), "%d,%d", drove_up, drove_dn);
    } else if (drove_up >= 0) {
        snprintf(drv, sizeof(drv), "%d", drove_up);
    } else if (drove_dn >= 0) {
        snprintf(drv, sizeof(drv), "%d", drove_dn);
    }
    probe_emitf("{\"t\":\"driving\",\"up\":[%s],\"down\":[%s],"
                "\"how\":\"pull\",\"ohms\":45000,\"ua\":73,"
                "\"driven\":[%s],\"ma\":%d,\"period_ms\":%d,\"why\":\"%s\","
                "\"msg\":\"pulling %s up and %s down through the internal "
                "~45k - about 73 uA a pin, no output driver anywhere - and "
                "swapping the two every %d ms%s\"}",
                lu, ld, drv, drv[0] ? 5 : 0, period_ms, what, lu, ld,
                period_ms,
                drv[0] ? ". GPIO(s) in 'driven' are the exception: those are "
                         "pushed at 5 mA, because a pull did not move them"
                       : "");
}

static void drive_group(const int *pins, int n, int level)
{
    /* The one place every blind drive passes through. A board that keeps
     * resetting is a board something here is shorting, and the way to stop
     * that is to stop. */
    if (probe_safe_mode()) {
        return;
    }
    if (n > s_drive_cap) {
        n = s_drive_cap;                    /* never exceed the cap */
    }
    /* Weakest drive while exploring, and checked. If a measurement was wrong
     * and this pin is driven by something else, ~5 mA of contention is
     * survivable where the 40 mA default may not be - and it is still enough
     * to switch a MOSFET gate or an enable line, which is all a backlight
     * needs. probe_drive_checked() then reads the pad back: a pin that will
     * not follow 5 mA is released before the question is even asked, and
     * struck off, so no later split drives it again. @req HW-8 */
    for (int i = 0; i < n; i++) {
        probe_drive_checked(pins[i], level);
    }
}

static void release_group(const int *pins, int n)
{
    probe_release(pins, n);
}
