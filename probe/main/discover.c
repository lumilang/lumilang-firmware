/*
 * Working out a board that is in no board file.
 *
 * The arithmetic is why this needs a corpus at all. Choosing an ordered
 * 16-pin data bus from the ~30 usable GPIOs on an S3 is about 3e21
 * possibilities, and adding WR/RD/DC takes it past 6e24 - not slow, but
 * impossible. The 152 pin maps harvested from other projects turn that into a
 * list you can walk in a couple of minutes.
 *
 * Measurement then orders that list. It does not decide it: a panel's data
 * inputs are high-impedance, so a wired data pin does not have to look
 * different from a floating one. On the boards measured so far it does - real
 * data lines came back loaded rather than free - so loading is treated as
 * evidence for a candidate and never as proof, and a pin the chip reserves is
 * the one thing that rules a candidate out outright.
 *
 * The panel is the judge. Everything above only decides what order to ask it
 * in.
 */
/* @req HW-4 begin */
#include <string.h>

#include <string.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_chip_info.h"
#if CONFIG_IDF_TARGET_ESP32
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#endif
#include "board_profiles.h"
#include "logic.h"
#include "probe.h"

#define TRY_LIMIT 6
#define MAX_BL    24

/* Never drive more than this many pins at once.
 *
 * Per pin the limit is comfortable - the weakest drive strength is about
 * 5 mA and the absolute maximum is 40 - but the constraint that bites is
 * cumulative, across a whole power domain, and it is the one nobody checks
 * because each individual pin looks fine. Thirteen at once was unbounded.
 *
 * In practice most candidates measure free, meaning high impedance and
 * approximately no current at all. This cap is not derived from that: it is
 * a bound for the case where the measurement was wrong, which is the only
 * case that matters here. */
#define DRIVE_MAX 8

/* How many pins the current phase may hold at once, and what to call it in
 * the log. The ordinary search drives DRIVE_MAX at the weakest strength; the
 * last-resort pass drives pins that measure as if they were grounded, so it
 * drives PL_BL_LAST_RESORT_GROUP of them and says which phase it is in. The
 * `why` string is what lets a recorded run be checked for that afterwards. */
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

/* The rest state, asked once per run. -1 until it has been. */
static int s_baseline = -1;

static void drive_group(const int *pins, int n, int level);
static void release_group(const int *pins, int n);
static void announce(const char *what, const int *pins, int n, int level);
static void announce_pull(const char *what, const int *up, int n_up,
                          const int *dn, int n_dn, int drove_up,
                          int drove_dn, int period_ms);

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
        vTaskDelay(pdMS_TO_TICKS(400));
    }
    release_group(s_blink.pins, s_blink.n);
    s_blink_task = NULL;
    vTaskDelete(NULL);
}

static void blink_start(const int *pins, int n, int level)
{
    if (probe_safe_mode()) {
        return;
    }
    if (s_blink_task) {
        return;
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
    xTaskCreate(blink_task, "probe_blink", 2560, NULL, 3, &s_blink_task);
}

static void blink_stop(void)
{
    s_blink.run = false;
    probe_emitf("{\"t\":\"released\"}");
    for (int i = 0; i < 40 && s_blink_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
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

/*
 * Returns the backlight pin, or -1 if it could not be established.
 *
 * Two things have to be worked out before the search means anything, and
 * getting either wrong makes every answer noise.
 *
 * The rest state. If the panel is already lit - the pin floats high, or is
 * pulled up, or a previous bring-up left it driven - then "did it light up?"
 * answers yes whichever group was driven, and the search converges on
 * whatever happened to be in the first half. So ask what it is doing before
 * touching anything, and when it is already lit, look for it going dark.
 *
 * The polarity. Driving a pin high only finds an active-high backlight; an
 * active-low board stays put and gets written off. We do not know which this
 * is, so we find out - one probe against the whole candidate set settles it,
 * which costs a question once rather than a question per split.
 */
static int find_backlight(const int *pins, int n, bool *rest_lit, int *level_out)
{
    static const probe_option_t LIT[] = {
        {"lit",  "Glowing - the screen is lit up, even if it shows nothing"},
        {"dark", "Not glowing - the screen is completely dark"},
        {"tell", "I cannot tell"},
        {"stop", "Stop"},
    };
    /* "Lit or dark" reads as a question about the picture. It is a question
     * about the lamp behind it, and a blank white glow is the answer that
     * matters most - so ask about the glow and say that content is not it.
     *
     * Asked once per run, not once per pass. The search now runs up to three
     * times - a board-file lookup, the ordinary field, then the last-resort
     * pins - and asking the same question about the same rest state three
     * times spends attention on something that has not changed. */
    if (s_baseline < 0) {
        s_baseline = probe_ask("bl.baseline",
                               "Nothing is being driven yet. Ignore whether there "
                               "is a picture and look only at the backlight: is "
                               "the screen glowing at all?",
                               PROBE_UI_BUTTONS, LIT, 3, 120000);
    }
    int base = s_baseline;
    if (base < 0 || base >= 2) {
        return -1;                          /* cannot tell, or stopped */
    }
    *rest_lit = (base == 0);

    /* Positive, negative, no-change - three outcomes, not two. Merging the
     * last two loses a real distinction: a group that leaves the panel
     * steadily lit contains the pin and something is holding it on, which is
     * a different fact from a group that changes nothing at all. */
    /* Every option says when it happened, because the answer that broke a
     * real run did not. "It blinked, but it is dark now" was read as "I saw it
     * blink at some point earlier", which is true of the previous test and not
     * of this one - and a yes about the wrong group sends the search into the
     * half that cannot contain the pin. So each option is anchored to this
     * test, and the one that means "earlier" is now spelled out. */
    /* Three answers and two controls. An earlier version had seven, each
     * carefully worded to capture a distinction the search could use - when
     * it blinked, whether it stayed on, whether the light was the panel at
     * all. Every one of those distinctions was real. None of them survived
     * contact with somebody looking at a screen and wanting to say what they
     * saw, and a question nobody can answer quickly is answered wrongly.
     *
     * What the search actually needs is one bit: is the pin in this group or
     * not. Permanently white is a yes - the pin controls the panel and
     * something holds it on when we let go - and it is kept apart because it
     * is a different thing to see, not because the search needs it. */
    static const probe_option_t CHANGED[] = {
        {"blink", "Blinking"},
        {"none",  "Not blinking"},
        {"on",    "Permanently white"},
        {"again", "Show me again"},
        {"stop",  "Stop"},
    };
    /* The LED trap, moved out of the options and into the question. A run
     * was lost to GPIO2 - the onboard LED on most classic ESP32 modules -
     * because "something blinked" was true and there was no way to say it was
     * not the screen. Naming it here costs one clause and no extra button. */
    const char *q = "Watch the SCREEN - not any LED on the board. Is it "
                    "blinking?";

    /* Polarity, in chunks no larger than the current cap. Chunking is forced
     * by the cap rather than chosen, but it costs nothing: a chunk that
     * responds has also localised the pin to that chunk, which is the first
     * step of the search done for free. */
    int level = -1, found_lo = 0, found_hi = n;
    for (int try_level = 1; try_level >= 0 && level < 0; try_level--) {
        for (int base = 0; base < n && level < 0; base += s_drive_cap) {
            int len = (n - base > s_drive_cap) ? s_drive_cap : n - base;
            for (;;) {
                blink_start(&pins[base], len, try_level);
                int a = probe_ask("bl.polarity", q, PROBE_UI_BUTTONS, CHANGED, 5, 120000);
                blink_stop();
                if (a == 3) {
                    continue;               /* show it again, same group */
                }
                if (a == 4 || a < 0) {
                    return -1;
                }
                if (a == 0 || a == 2) {     /* blinking, or held on */
                    found_lo = base;
                    found_hi = base + len;
                /* Steady-on still means these pins control it - the release
                 * is being overridden by a pull-up, which is a fact worth
                 * keeping rather than a reason to look elsewhere. */
                if (a == 2) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"permanently white rather than "
                                "blinking - the pin is in this group and "
                                "something holds it lit when we let go, which "
                                "is usually an external pull-up\"}");
                }
                    level = try_level;
                }
                break;
            }
        }
    }
    if (level < 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"neither polarity changed anything on "
                    "any candidate pin, so the backlight is not on one of them - "
                    "it may be always on, or behind an IO expander\"}");
        return -1;
    }
    *level_out = level;
    if (n == 1) {
        /* Nothing left to narrow. The polarity question drove this one pin and
         * the answer was about it, so asking again would be asking the same
         * question twice - which is how a lookup turns back into a search. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"one candidate, and it answered - "
                    "so that answer is the whole result and there is nothing "
                    "left to narrow\"}");
        drive_group(&pins[0], 1, *rest_lit ? !level : level);
        return pins[0];
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight responds to being driven "
                "%s, so it is active %s. Narrowing to which pin.\"}",
                level ? "high" : "low", level ? "high" : "low");

    /* Search the chunk that answered. A positive answer stashes the half it
     * excluded, so one wrong "it blinked" no longer puts the real pin out of
     * reach - the search comes back for that half instead of concluding. */
    pl_bisect_t bs;
    pl_bisect_begin(&bs, found_lo, found_hi);
    for (;;) {
        int lo, hi;
        if (!pl_bisect_ask(&bs, &lo, &hi)) {
            /* Chunk exhausted. If the field is wider than the chunk, the
             * answer that picked this chunk is the one now in doubt, so try
             * what is left rather than reporting no backlight. */
            if (pl_bisect_result(&bs) >= 0 || (found_lo == 0 && found_hi == n)) {
                break;
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing in that group held "
                        "up on its own, so the answer that chose it was "
                        "probably about something else - trying the pins it "
                        "excluded rather than giving up\"}");
            int rest_lo = (found_lo > 0) ? 0 : found_hi;
            int rest_hi = (found_lo > 0) ? found_lo : n;
            pl_bisect_begin(&bs, rest_lo, rest_hi);
            found_lo = rest_lo;
            found_hi = rest_hi;
            continue;
        }
        int a;
        do {
            blink_start(&pins[lo], hi - lo, level);
            a = probe_ask(hi - lo == 1 ? "bl.confirm" : "bl.glow", q,
                          PROBE_UI_BUTTONS, CHANGED, 5, 120000);
            blink_stop();
        } while (a == 3);                   /* "show me again" */
        if (a == 4 || a < 0) {
            return -1;
        }
        /* Blinking, having blinked, or steady on all mean the pin is here. */
        pl_bisect_say(&bs, a == 0 || a == 2);
    }
    int idx = pl_bisect_result(&bs);
    if (idx < 0) {
        return -1;
    }
    int lo = idx;
    /* Leave it on, because everything after this has to be visible. */
    drive_group(&pins[lo], 1, *rest_lit ? !level : level);
    return pins[lo];
}

static bool measured_loaded(const char *state)
{
    if (!strcmp(state, "active")) {
        return true;                        /* driven, so certainly connected */
    }
    /* Anything that is not following our internal pull is connected to
     * something. Which is what a pin wired to a panel looks like. */
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0
        && strcmp(state, "unusable") != 0;
}

/* Set when the backlight turned out to be the last thing discovered, which
 * makes every answer given before it an answer about a dark screen. The
 * colour stage needs to know: a white panel means something different when
 * the lamp has only just come on. */
static bool s_bl_late = false;

bool probe_backlight_found_late(void)
{
    return s_bl_late;
}

/* ---- what the run knows about the lamp, and how it takes it back -------- */

/*
 * The backlight search can fail and the backlight can still be found, because
 * the operator goes on looking at the panel for the rest of the run. Two
 * things happen after a failed search that are evidence about it:
 *
 *   - the panel lights up during a trial. The operator can say so, and the
 *     trial names the pins it was driving, so that answer localises the lamp
 *     immediately rather than starting a new blind search;
 *   - the operator reports a blank or dark screen at a later stage. That is
 *     not a fact about the pin map when nothing is lighting the glass, and
 *     the honest response is to go back to the lamp rather than carry a
 *     failed verdict to the end of the run.
 *
 * Both feed one mechanism. It runs at most once per run - the bound is a
 * counter, not a subtlety - and it only ever reconsiders pins this run has a
 * specific reason to suspect.
 */
static int  s_bl_last[MAX_BL];              /* excluded as reading grounded */
static int  s_bl_nlast;
static int  s_bl_trial[MAX_BL];             /* pins the last trial drove */
static int  s_bl_ntrial;
static bool s_bl_known;                     /* a verdict exists */
static int  s_bl_pin = -1;
static int  s_bl_level = 1;                 /* the level that lights it */
static bool s_bl_retried;                   /* the loop, bounded */

bool probe_backlight_known(void)
{
    return s_bl_known;
}

bool probe_backlight_verdict(int *pin, int *level)
{
    if (!s_bl_known) {
        return false;
    }
    if (pin) {
        *pin = s_bl_pin;
    }
    if (level) {
        *level = s_bl_level;
    }
    return true;
}

/* One place that records a verdict, because there are four that reach one -
 * the search, the retry, the map's own pin confirmed by the operator, and the
 * rescue ladder - and three of them used to set the flag without setting the
 * level, which left every later holder guessing at the polarity. */
void probe_backlight_set_verdict(int pin, int level, bool late)
{
    s_bl_known = true;
    s_bl_pin = pin;
    s_bl_level = level ? 1 : 0;
    if (late) {
        s_bl_late = true;
    }
}

/* Add a pin to whichever tier its measurement puts it in.
 *
 * A pin appears in exactly one tier, and the first classification wins - the
 * corpus frequency table is walked before the candidate maps, so a pin the
 * corpus knows keeps the rank the corpus gave it. */
static void bl_add(int pins[][MAX_BL], int *n, int p,
                   const char *state, int mv, int mv_up)
{
    pl_bl_tier_t tier = pl_backlight_tier(state, mv, mv_up);
    if (tier == PL_BL_NEVER) {
        return;
    }
    for (int t = 1; t <= PL_BL_FREE; t++) {
        for (int i = 0; i < n[t]; i++) {
            if (pins[t][i] == p) {
                return;                     /* already placed */
            }
        }
    }
    if (n[tier] < MAX_BL) {
        pins[tier][n[tier]++] = p;
    }
}

/* Insertion sort by how often the corpus has used each pin as a backlight. */
static void bl_rank(int *pins, int n)
{
    for (int i = 1; i < n; i++) {
        int v = pins[i], rank_v = 99;
        for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
            if (!strcmp(PROBE_PIN_FREQ[f].role, "backlight")
                && PROBE_PIN_FREQ[f].pin == v) {
                rank_v = (int) f;
                break;
            }
        }
        int j = i - 1;
        while (j >= 0) {
            int rank_j = 99;
            for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
                if (!strcmp(PROBE_PIN_FREQ[f].role, "backlight")
                    && PROBE_PIN_FREQ[f].pin == pins[j]) {
                    rank_j = (int) f;
                    break;
                }
            }
            if (rank_j <= rank_v) {
                break;
            }
            pins[j + 1] = pins[j];
            j--;
        }
        pins[j + 1] = v;
    }
}

/* The pins the pull-up cannot lift, driven in twos, with consent. */
static int search_pinned(const int *pins, int n, bool *rest_lit, int *level)
{
    static const probe_option_t GO[] = {
        {"go",   "Try them"},
        {"skip", "Skip - finish without a backlight"},
    };
    probe_emitf("{\"t\":\"note\",\"msg\":\"everything safer has been tried, which "
                "leaves the %d pin(s) an internal pull-up cannot lift at "
                "all\",\"tier\":\"driven\"}", n);
    /* The reasoning goes in a note, not in the question. A question is
     * escaped through a 160-byte buffer on its way out, so a long one is cut
     * in half silently - which is the same class of defect as the unescaped
     * quote in PROBING.md section 9, and just as invisible. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"these pins cannot be lifted by an "
                "internal pull-up, which means either something is driving them "
                "low or they carry a pull-down stiffer than about 2k - and no "
                "measurement separates those two. A backlight enable at rest "
                "looks exactly like this, and on this project's 7-inch board it "
                "is exactly this. Driving one that really is driven puts two "
                "outputs in contention, so they go %d at a time at the weakest "
                "drive strength.\"}", PL_BL_LAST_RESORT_GROUP);
    if (probe_ask("bl.pinned",
                  "Everything safer has been tried. The pins left could be a "
                  "backlight at rest, or could be driven low. Try them, two at "
                  "a time?",
                  PROBE_UI_BUTTONS, GO, 2, 120000) != 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"declined - finishing without a "
                    "backlight verdict\"}");
        return -1;
    }
    int saved_cap = s_drive_cap;
    const char *saved_why = s_drive_why;
    s_drive_cap = PL_BL_LAST_RESORT_GROUP;
    s_drive_why = "backlight test - pinned tier";
    int got = find_backlight(pins, n, rest_lit, level);
    s_drive_cap = saved_cap;
    s_drive_why = saved_why;
    if (got >= 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"GPIO %d cannot be lifted by a "
                    "pull-up and lights the panel, so it is an enable at rest "
                    "behind a stiff pull-down rather than a driven line. That "
                    "reading is not evidence against a backlight pin, and is no "
                    "longer treated as though it were.\",\"pin\":%d}", got, got);
    }
    return got;
}

/* What is being driven right now, kept so that "the backlight just came on"
 * has somewhere to look.
 *
 * The map's own backlight pin goes first: it is the single most likely answer,
 * and if holding it alone keeps the panel lit the search is over in one
 * question - which is the whole point of the control. It is the pin the trial
 * already reported as {"t":"roles",...,"backlight":N}, so the operator's
 * answer names it with no further search. The rest of the map follows, because
 * the lamp could be on any pin the trial happened to drive, and halving within
 * just those is a handful of questions rather than a new blind search.
 *
 * Called from probe_panel_up, so every path that raises a panel records it -
 * the discovery trials, the rescue ladder's rebuilds, and the `panel` command
 * alike. It used to be called only from the trial loop, which meant a lamp
 * that appeared during a rescue step had nothing specific to look at. */
void probe_backlight_note_driven(const probe_board_t *b)
{
    s_bl_ntrial = 0;
    int bp = b->sig[pl_backlight_slot((pl_bus_t) b->bus)];
    if (bp >= 0 && bp <= 48 && !probe_pin_is_dangerous(bp)) {
        s_bl_trial[s_bl_ntrial++] = bp;
    }
    for (int k = 0; k < 7 && s_bl_ntrial < MAX_BL; k++) {
        int p = b->sig[k];
        if (p < 0 || p > 48 || probe_pin_is_dangerous(p)) continue;
        bool dup = false;
        for (int j = 0; j < s_bl_ntrial; j++) dup |= (s_bl_trial[j] == p);
        if (!dup) s_bl_trial[s_bl_ntrial++] = p;
    }
    for (int k = 0; k < b->data_width && s_bl_ntrial < MAX_BL; k++) {
        int p = b->data[k];
        if (p < 0 || p > 48 || probe_pin_is_dangerous(p)) continue;
        bool dup = false;
        for (int j = 0; j < s_bl_ntrial; j++) dup |= (s_bl_trial[j] == p);
        if (!dup) s_bl_trial[s_bl_ntrial++] = p;
    }
}

/*
 * Go back to the lamp, with what the run has learned since it gave up.
 *
 * `reason` says what triggered it, and goes in the log. `hint` is a pin the
 * caller has specific reason to suspect - the backlight named by the map that
 * was being driven when the light appeared - or -1.
 *
 * Returns true when a backlight was found, in which case everything judged on
 * a dark screen before now is worth judging again.
 */
bool probe_backlight_retry(const char *reason, int hint)
{
    if (s_bl_known) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight is already known to "
                    "be on GPIO %d, so there is nothing to go back for\","
                    "\"pin\":%d}", s_bl_pin, s_bl_pin);
        return false;
    }
    if (s_bl_retried) {
        /* Once. A second pass over the same pins asks the same questions and
         * gets the same answers, and a loop that cannot end is worse than a
         * run that ends without a backlight. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search has already "
                    "been re-run once this session, so it is not run again - "
                    "the pins it would reconsider are the same ones\"}");
        return false;
    }

    /* The field: the hint first, then whatever the trials drove as a
     * backlight, then the pins the search set aside as reading grounded.
     * Nothing else - a retry that reconsiders everything is the search that
     * already failed. */
    int field[MAX_BL], n = 0;
    if (hint >= 0 && hint <= 48 && !probe_pin_is_dangerous(hint)) {
        field[n++] = hint;
    }
    for (int i = 0; i < s_bl_ntrial && n < MAX_BL; i++) {
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (field[k] == s_bl_trial[i]);
        if (!dup) field[n++] = s_bl_trial[i];
    }
    for (int i = 0; i < s_bl_nlast && n < MAX_BL; i++) {
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (field[k] == s_bl_last[i]);
        if (!dup) field[n++] = s_bl_last[i];
    }
    if (n == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"nothing new to suspect - the "
                    "backlight search had no pins it set aside and no trial has "
                    "named one, so going back over it would ask the same "
                    "questions again\"}");
        return false;
    }

    s_bl_retried = true;
    /* Whatever is driving the panel has to let go first. This is called from
     * stages that run with a map up, and driving a pin the panel driver is
     * also driving is two outputs on one pin - a short, not a glitch. Doing
     * it here rather than in each caller is the point: the guard belongs
     * where the driving happens.
     *
     * And the same argument says who puts it back. Six stages can now trigger
     * this - four of them mid-question, with a picture on the glass - and a
     * caller that has to remember to reapply the panel is a caller that will
     * forget. So the panel is restored below, on both outcomes. */
    bool was_up = probe_panel_is_up();
    probe_panel_down();
    char list[128] = "";
    for (int i = 0; i < n && strlen(list) < sizeof(list) - 8; i++) {
        char one[8];
        snprintf(one, sizeof(one), "%s%d", i ? "," : "", field[i]);
        strlcat(list, one, sizeof(list));
    }
    probe_emitf("{\"t\":\"stage\",\"name\":\"backlight\",\"doing\":\"going back to "
                "the backlight with what the run has learned since\"}");
    /* Two lines. The reason is operator-supplied prose up to about 140
     * characters and the pin list up to 128, and both plus the explanation on
     * one line came within a few dozen bytes of the emit buffer - which is not
     * a margin, it is a coincidence. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"%s. That is new evidence about the "
                "lamp.\",\"reason\":\"%s\"}", reason, reason);
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search runs again over "
                "just the pins this run now suspects: %s. These are the only "
                "pins about to be driven.\"}", list);

    /* Two at a time: the field is mostly pins the first pass set aside for
     * measuring like ground, and the reason it set them aside still stands. */
    int saved_cap = s_drive_cap;
    const char *saved_why = s_drive_why;
    s_drive_cap = PL_BL_LAST_RESORT_GROUP;
    s_drive_why = "backlight test - pinned tier";
    bool rest_lit = false;
    int level = 1;
    int got = find_backlight(field, n, &rest_lit, &level);
    s_drive_cap = saved_cap;
    s_drive_why = saved_why;

    if (got < 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"none of the suspected pins lit the "
                    "panel either. The lamp may be behind an IO expander or on "
                    "the panel's own supply, neither of which this probe can "
                    "reach - and that is now a measured statement rather than a "
                    "gap.\"}");
        if (was_up) {
            probe_panel_reapply();
        }
        return false;
    }
    probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,\"active\":\"%s\","
                "\"rest_state\":\"%s\",\"note\":\"found on the second pass, from "
                "evidence the first pass did not have. Everything judged before "
                "this was judged on a dark screen.\"}",
                got, level ? "high" : "low", rest_lit ? "lit" : "dark");
    probe_backlight_set_verdict(got, level, true);
    if (was_up) {
        /* The stage that called this had a map up and a question on screen.
         * Put it back, lit this time, so the caller can ask again rather than
         * finding itself holding a panel that is no longer there. */
        probe_panel_reapply();
    }
    return true;
}


/* ---- what a matched board file settles, and what it refuses ------------ */
/* @req HW-5 */

/*
 * Stage 3 matches the live touch bus against the board files and reports each
 * hit with `pins_known`. Until now nothing downstream used that: the file went
 * into the same ranking as 154 harvested maps and could be, and was, outranked
 * by them.
 *
 * That is how the 7" run ended. The board matched a file that says bus rgb,
 * 800x480, backlight GPIO2 - every fact the run was trying to establish, read
 * off a schematic by a person. The run then ranked six SPI maps, drove all
 * six, and declared a 240x240 SPI panel.
 *
 * A board file is not a better guess. It is a fact needing one confirmation.
 *
 * That file is inert now, and deliberately: a probe handed the answer cannot
 * demonstrate that it could have found it, so the two Elecrow files are
 * commented out and the same wirings have to be earned from the published
 * corpus, which carries both. This code is unchanged by that - it is about
 * what to do WHEN a file matches, and dlc35010r still does. It is written
 * down here rather than deleted because the rule it states is the one that
 * will matter again the moment a file comes back.
 */

/* Does this file actually state a pin map? The same test probe_match_boards
 * reports as `pins_known`, so the refusal below and the match line above can
 * never disagree about what the file claims. */
static bool file_states_pins(const probe_board_t *b)
{
    return b->sig[0] != PIN_UNKNOWN;
}

/* The board file this run has matched, if exactly one did.
 *
 * Exactly one on purpose: two files on the same touch bus disagree about
 * something, and a contradiction between two facts is not a fact. With three
 * board files it cannot happen today; the check is here because the rule the
 * caller applies - "refuse anything that contradicts this" - is only sound for
 * a single unambiguous match. */
static const probe_board_t *matched_board_file(int sda, int scl, int *count)
{
    const probe_board_t *first = NULL;
    int n = 0;
    if (sda >= 0) {
        for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
            const probe_board_t *fb = &PROBE_BOARDS[i];
            if (fb->touch[0] != sda || fb->touch[1] != scl) {
                continue;
            }
            if (!first) {
                first = fb;
            }
            n++;
        }
    }
    if (count) {
        *count = n;
    }
    return (n == 1) ? first : NULL;
}

/* @req HW-4
 *
 * A touch bus can also name a candidate directly, through PROBE_REF rather
 * than a board file - probe_match_boards() already reports this to the log
 * as "source":"reference", but that was informational only: nothing
 * downstream ever used it, so a candidate this exact measurement named could
 * still lose a tie to one with no name at all, on nothing but which index it
 * happens to occupy in the corpus array. Exactly one on purpose, the same
 * rule this function applies above: two reference entries on the same touch
 * bus disagree about something, and there is no name worth trusting in that
 * case. */
static const probe_ref_board_t *matched_ref_board(int sda, int scl, int *count)
{
    const probe_ref_board_t *first = NULL;
    int n = 0;
    if (sda >= 0) {
        for (size_t i = 0; i < PROBE_REF_COUNT; i++) {
            const probe_ref_board_t *r = &PROBE_REF[i];
            if (r->sda != sda || r->scl != scl) {
                continue;
            }
            if (!first) {
                first = r;
            }
            n++;
        }
    }
    if (count) {
        *count = n;
    }
    return (n == 1) ? first : NULL;
}

/* Exact membership in a comma-separated alias list, trimming the space
 * board_profiles.h always writes after each comma. A plain substring test
 * let "esp32_8048s070" match inside "esp32_8048s070c" - a different board,
 * one letter apart, one rgb resolution apart. */
static bool alias_list_contains(const char *list, const char *needle)
{
    if (!list || !needle || !needle[0]) {
        return false;
    }
    size_t need_len = strlen(needle);
    const char *p = list;
    while (*p) {
        while (*p == ' ' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && *p != ',') {
            p++;
        }
        const char *end = p;
        while (end > start && end[-1] == ' ') {
            end--;
        }
        if ((size_t) (end - start) == need_len
            && strncmp(start, needle, need_len) == 0) {
            return true;
        }
    }
    return false;
}

/* Does the touch-bus reference match name this candidate - by its id, or by
 * an alias either side already lists? Checked both ways, because which one
 * happens to spell a given name is an accident of which corpus entry was
 * harvested first. */
static bool candidate_named_by_ref(const probe_candidate_t *c,
                                   const probe_ref_board_t *ref)
{
    if (!ref) {
        return false;
    }
    if (strcmp(ref->id, c->id) == 0 || alias_list_contains(ref->aliases, c->id)) {
        return true;
    }
    return alias_list_contains(c->aliases, ref->id);
}

/* A tie is not a coin flip when the touch bus already named one side of it:
 * esp32_4827s043c and esp32_4827s043 score identically from the pin
 * inventory alone - the same control pins, the same sixteen colour lines in
 * a different order - and the one an actual measurement named was ranked
 * behind the one it did not, on nothing but array order. Only breaks an
 * exact tie; a real score difference still wins on its own. */
static bool rank_better(int score, int best_score, const probe_candidate_t *c,
                        const probe_candidate_t *best,
                        const probe_ref_board_t *ref)
{
    if (score != best_score) {
        return score > best_score;
    }
    return candidate_named_by_ref(c, ref) && !candidate_named_by_ref(best, ref);
}

/* The board file's own configuration, so a refusal is still an answer. */
static void report_board_file(const probe_board_t *b)
{
    probe_emitf("{\"t\":\"config\",\"source\":\"board file\",\"id\":\"%s\","
                "\"controller\":\"%s\",\"bus\":\"%s\",\"width\":%d,"
                "\"height\":%d,\"backlight\":%d}",
                b->id, b->controller, pl_bus_name((pl_bus_t) b->bus),
                b->width, b->height,
                b->sig[pl_backlight_slot((pl_bus_t) b->bus)]);
}

/* The last gate before the run states its answer.
 *
 * Everything ranked has already been filtered against the matched file, so
 * this should never fire - which is exactly why it is here. A verdict is what
 * the whole run is for, and one that contradicts a schematic on file is worse
 * than no verdict at all: it is confidently wrong and nothing downstream can
 * tell. Cheap to check, and it fails loudly rather than silently. */
static bool verdict_agrees(const probe_candidate_t *c, const probe_board_t *mb)
{
    if (!mb) {
        return true;
    }
    pl_agree_t a = pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                       (pl_bus_t) mb->bus, mb->width, mb->height);
    if (a == PL_AGREE_OK) {
        return true;
    }
    probe_emitf("{\"t\":\"withheld\",\"id\":\"%s\",\"against\":\"%s\","
                "\"disagrees_on\":\"%s\",\"msg\":\"this map would have been "
                "reported as the board, and it contradicts the board file this "
                "run matched - %s %dx%d against %s %dx%d. A verdict that "
                "disagrees with a schematic on file is not a finding.\"}",
                c->id, mb->id, a == PL_AGREE_BUS ? "bus" : "panel size",
                pl_bus_name((pl_bus_t) c->bus), c->width, c->height,
                pl_bus_name((pl_bus_t) mb->bus), mb->width, mb->height);
    return false;
}


/* ---- rgb: attempting a bus instead of refusing it ----------------------
 * @req HW-5
 *
 * What makes this attemptable at all is that an rgb panel has no controller.
 * There is nothing to initialise and nothing to get wrong about an init table:
 * the S3's LCD_CAM peripheral clocks sixteen colour lines, three syncs and a
 * pixel clock out of a frame buffer, forever, and the panel is a shift
 * register that either receives that or does not.
 *
 * So the failure hierarchy is sharp, and it is the design:
 *
 *     pclk on the wrong pin   nothing at all
 *     DE on the wrong pin     usually nothing
 *     sync polarity           a picture, rolling
 *     porches                 a picture, shifted or wrapped
 *     active size             a picture, torn or slanted
 *     clock rate              a picture, flickering
 *     data order              a picture, wrong colours
 *
 * Everything below the top two is *visible*, which means the operator can
 * describe it and pl_rgb_correct can act on the description. Everything at the
 * top two is silent, which is why "nothing" is the one answer here worth
 * spending a second attempt on - and why that attempt moves the pixel clock.
 *
 * The measured case this is designed against: two boards in one family differ
 * in exactly one pin, pclk 42 against pclk 0, with DE, both syncs, the
 * backlight and all sixteen colour lines identical and in the same order. Rank
 * either of them first and the other is a black screen. That is not a search
 * over 3e21 possibilities, it is a choice between three or four pins that the
 * corpus has ever used for a pixel clock.
 */
typedef enum {
    RGBT_DREW,      /* stripes, in the right colours - the map is the board */
    RGBT_CLOSE,     /* colours only - pixels land and it is a real soft
                     * success, not a guess: only the data-line order is left,
                     * which is a property of the map rather than of the
                     * timing */
    /* The ladder ran out with a picture still there and no clean verdict -
     * "gave up", not "converged". Used to share RGBT_CLOSE's value with the
     * colours case above, which made a real weak guess indistinguishable
     * from a confirmed soft success both in what discover.c did with it
     * (accepted immediately, either way) and in what the run told the
     * operator (nothing). */
    RGBT_SPENT,
    /* The same question, asked again about the same trial, got a different
     * answer - see PL_RGB_REPEAT_OBSERVATIONS. The connection is what that
     * says something about, not the timing, so this is not folded into
     * RGBT_NOTHING or RGBT_SPENT; both of those are real findings about the
     * map and this is a finding about the run itself. */
    RGBT_UNSTABLE,
    RGBT_NOTHING,   /* nothing, after every pixel clock worth trying */
    RGBT_STOP,      /* the operator stopped */
    RGBT_REFUSED,   /* not driven, and the reason was named */
    RGBT_LAMP,      /* the answer was about the backlight, not about this map */
    RGBT_CONTROL,   /* the four control pins scan this panel; the sixteen do not */
} rgb_try_t;

/* Consent for the rgb path, asked once a run. Reset by probe_discover. */
static bool s_rgb_asked, s_rgb_allowed;
/* The box/listing resolution, asked once a run - see pl_rgb_size_question.
 * s_rgb_size_hint_w is 0 until a real answer parses, which is also how
 * "asked, but nothing usable was said" is told apart from "not asked yet". */
static bool s_rgb_size_asked;
static int s_rgb_size_hint_w, s_rgb_size_hint_h;
/* How many rgb candidates this whole run has actually driven pins for -
 * REFUSED trials do not count, because nothing was asked or risked. See
 * PL_RGB_CANDIDATE_BUDGET at the call site in probe_discover. */
static int s_rgb_attempts;

/* @req HW-22
 * The whole run's rgb budget, not one candidate's ladder (PL_RGB_CORRECTIONS
 * already bounds that). Real transcript evidence: rank 3 (esp32_4827s043)
 * spent its own ladder and rank 4 (esp32_4827s043c - the NAMED match from
 * the wiring-identity stage) was never tried at all, because the run
 * accepted rank 3's unconfirmed guess the moment its ladder ran out. Three
 * candidates is enough room for that not to happen again while still being a
 * bounded number of ~20-pin trials on hardware nobody has identified yet -
 * the same "a few rungs, not a search" reasoning PL_RGB_CORRECTIONS and
 * PL_RGB_BAND_RUNGS already use. */
#define PL_RGB_CANDIDATE_BUDGET 3

/* Every pin one rgb map drives, in the order they are reported. */
static int rgb_pins(const probe_candidate_t *c, int *out)
{
    int n = 0;
    for (int k = 0; k < 4; k++) {           /* de, vsync, hsync, pclk */
        if (c->sig[k] >= 0) {
            out[n++] = c->sig[k];
        }
    }
    for (int k = 0; k < c->data_width; k++) {
        if (c->data[k] >= 0) {
            out[n++] = c->data[k];
        }
    }
    return n;
}

/* ---- the four pins first ------------------------------------------------
 *
 * See the block comment in logic.h for why the search decomposes this way.
 * What lives here is the part that touches pins and asks a person.
 *
 * Two things this phase depends on, and both are stated rather than assumed.
 *
 * It needs the lamp. Every answer given about a dark panel is an answer about
 * the lamp, and this question - "is anything at all on the glass" - is exactly
 * the one a dark panel answers wrongly. So it runs only where the run has a
 * proved backlight verdict, and where there is none it stands aside and lets
 * the full trial run: that path carries the two lamp answers in its option
 * list and can recover a verdict, after which every later map gets the phase.
 *
 * And it never rejects a map on its own. A "nothing" here means the four pins
 * were wrong OR the pulls lost to something on the panel's inputs, and only
 * the first of those is a finding. What it does with a "nothing" is decline to
 * spend a twenty-pin trial on that pixel clock - which is what the pixel-clock
 * retry ladder used to cost, one full trial per alternative. The map is still
 * tried once on the control set that scanned, and where none scanned the
 * refusal says which pins were driven and what was seen.
 */
#define CTL_SEEN_MAX 24

/* Tuples this run has already asked about. 15 of the corpus's 42 rgb boards
 * share one control tuple, so a shortlist of six rgb maps commonly contains
 * two distinct tuples - and asking the same four pins twice spends the
 * operator's attention to learn nothing. */
static struct { signed char sig[4]; unsigned char ans; } s_ctl_seen[CTL_SEEN_MAX];
static int s_ctl_n;

#define CTL_SCANS  1
#define CTL_SILENT 2

static int ctl_recall(const signed char *sig)
{
    for (int i = 0; i < s_ctl_n; i++) {
        if (!memcmp(s_ctl_seen[i].sig, sig, 4)) {
            return s_ctl_seen[i].ans;
        }
    }
    return 0;
}

static void ctl_record(const signed char *sig, unsigned char ans)
{
    for (int i = 0; i < s_ctl_n; i++) {
        if (!memcmp(s_ctl_seen[i].sig, sig, 4)) {
            s_ctl_seen[i].ans = ans;
            return;
        }
    }
    if (s_ctl_n < CTL_SEEN_MAX) {
        memcpy(s_ctl_seen[s_ctl_n].sig, sig, 4);
        s_ctl_seen[s_ctl_n++].ans = ans;
    }
}

/* What the corpus knows about a control tuple: how many boards name it, the
 * commonest panel size behind it, and every pin any of them uses as a colour
 * line - written in the commonest map's own bus order, so the two halves of
 * that list are the two bytes of the bus. */
static const probe_rgb_control_t *ctl_corpus(const signed char *sig)
{
    for (size_t i = 0; i < PROBE_RGB_CONTROL_COUNT; i++) {
        const probe_rgb_control_t *r = &PROBE_RGB_CONTROL[i];
        if (r->de == sig[0] && r->vsync == sig[1] && r->hsync == sig[2]
            && r->pclk == sig[3]) {
            return r;
        }
    }
    return NULL;
}

/* Consent for the rgb path, asked once a run.
 *
 * A separate decision from discover.go, because it is a materially bigger
 * commitment than anything else this probe does - and it is asked before the
 * four-pin phase rather than only before the twenty-pin one, because four
 * outputs on unidentified hardware is smaller than twenty and is not zero. The
 * question says both numbers, so a yes is given knowing which one it usually
 * buys: most maps are now settled on four. */
static bool rgb_consent(void)
{
    static const probe_option_t RGBGO[] = {
        {"go",   "Yes - drive the RGB pins"},
        {"stop", "No - skip the RGB maps"},
    };
    if (s_rgb_asked) {
        return s_rgb_allowed;
    }
    s_rgb_asked = true;
    s_rgb_allowed = probe_ask("rgb.go",
                              "The next maps are RGB panels. Four pins are "
                              "driven first - the clock and the syncs, which "
                              "are what makes a panel scan - and the sixteen "
                              "colour lines only where those four prove out, "
                              "which is about 20 pins at a pixel clock. Pins "
                              "the chip reserves and pins something else is "
                              "driving are already excluded. Drive them?",
                              PROBE_UI_BUTTONS, RGBGO, 2, 120000) == 0;
    if (!s_rgb_allowed) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"rgb maps declined - they stay "
                    "in the ranking and are not tried, which is a choice about "
                    "risk rather than a finding about the board\"}");
    }
    return s_rgb_allowed;
}

/* @req HW-22
 * The box/listing resolution, asked once a run before the first rgb
 * candidate is driven - see pl_rgb_size_question. Free text rather than a
 * choice list, because "800x480" is a fact and a diagonal in inches is not
 * reliably one; pl_rgb_size_parse only ever acts on an exact match, so a
 * blank answer, a diagonal, or a typo all land the same way - no hint, not a
 * wrong one. */
static void rgb_size_hint(void)
{
    if (s_rgb_size_asked) {
        return;
    }
    s_rgb_size_asked = true;
    char line[96];
    if (probe_ask_line("rgb.size", pl_rgb_size_question(), line, sizeof(line),
                       120000) != 0) {
        return;
    }
    int w, h;
    if (pl_rgb_size_parse(line, &w, &h)) {
        s_rgb_size_hint_w = w;
        s_rgb_size_hint_h = h;
        probe_emitf("{\"t\":\"note\",\"msg\":\"read %dx%d from that - every rgb "
                    "candidate this run tries is seeded from it instead of from "
                    "the map's own declared size, wherever the two disagree\"}",
                    w, h);
    }
}

/* @req HW-22
 * Asks once (rgb_size_hint), then applies whatever hint that produced to
 * this one candidate: the map's own declared size unless the hint disagrees
 * with it, in which case the hint wins - a fact from the box or listing
 * outranks a harvested project's guess. */
static void rgb_seed_dims(const probe_candidate_t *c, int *seed_w, int *seed_h)
{
    rgb_size_hint();
    *seed_w = c->width;
    *seed_h = c->height;
    if (!s_rgb_size_hint_w
        || (s_rgb_size_hint_w == c->width && s_rgb_size_hint_h == c->height)) {
        return;
    }
    *seed_w = s_rgb_size_hint_w;
    *seed_h = s_rgb_size_hint_h;
    probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"this map declares "
                "%dx%d; the box/listing said %dx%d - seeding from that "
                "instead of from the map's guess\"}", c->id, c->width,
                c->height, *seed_w, *seed_h);
}

/* Not -1 (probe_ask's own "gave up") and not a valid pl_rgb_saw_t index, so
 * it cannot be mistaken for either. Returned by rgb_ask_saw_confirmed below. */
#define RGB_SAW_UNSTABLE (-2)

/* @req HW-22
 * Before an observed answer is trusted as the trigger for a correction, ask
 * again about the exact same drawn state - see PL_RGB_REPEAT_OBSERVATIONS in
 * logic.h. STOP, AGAIN and the two lamp answers pass through unrepeated:
 * none of them is a claim about this map's timing, so asking them twice
 * would spend the operator's attention on the apparatus rather than the
 * board.
 *
 * Real evidence forced this in: two runs of the identical firmware against
 * the identical board on 2026-09-14 produced two different failure shapes,
 * which a design that acts on one observation has no way to tell apart from
 * two different boards. */
static int rgb_ask_saw_confirmed(const probe_option_t *saw_opts, size_t nsaw,
                                 int first)
{
    if (first < 0 || first == PL_RGB_SAW_STOP || first == PL_RGB_SAW_AGAIN
        || first == PL_RGB_SAW_DARK || first == PL_RGB_SAW_BACKLIGHT) {
        return first;
    }
    for (int rep = 1; rep < PL_RGB_REPEAT_OBSERVATIONS; rep++) {
        if (!probe_bars()) {
            return first;    /* the redraw failed, not the operator - same as
                              * the ordinary AGAIN-failed case below */
        }
        int again;
        do {
            again = probe_ask("rgb.saw", pl_rgb_saw_question(),
                              PROBE_UI_BUTTONS, saw_opts, nsaw, 120000);
            if (again == PL_RGB_SAW_AGAIN && !probe_bars()) {
                break;
            }
        } while (again == PL_RGB_SAW_AGAIN);
        if (again == PL_RGB_SAW_AGAIN) {
            /* The redraw itself failed inside the loop above, not the
             * operator disagreeing - propagated up as-is so the caller's own
             * AGAIN handling covers it, the same as the very first ask's.
             * Falling through to the disagreement check below would report a
             * panel that stopped drawing as instability, which is a
             * different and wrong finding. */
            return PL_RGB_SAW_AGAIN;
        }
        if (again < 0 || again == PL_RGB_SAW_STOP) {
            return again;
        }
        if (again != first) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"asked again about the exact "
                        "same drawn state and got a different answer - %s the "
                        "first time, %s this time. That disagreement is the "
                        "finding: the connection is unstable, not that either "
                        "answer names the right correction\"}",
                        pl_rgb_saw_value(first), pl_rgb_saw_value(again));
            return RGB_SAW_UNSTABLE;
        }
    }
    return first;
}

/* @req HW-22
 * Remembers the state a correction is about to move away from, so a later
 * "worse" can put it back (rgb_revert_worse). One place rather than three,
 * so "what counts as the state before this correction" cannot drift between
 * the band ladder's two rungs and the generic one. */
static void rgb_note_fix(pl_rgb_timing_t *last_fix_t,
                         probe_candidate_t *last_fix_trial,
                         bool *have_last_fix, const pl_rgb_timing_t *pre_t,
                         const probe_candidate_t *pre_trial)
{
    *last_fix_t = *pre_t;
    *last_fix_trial = *pre_trial;
    *have_last_fix = true;
}

/* @req HW-22
 * A confirmed regression outranks the ladder - see PL_RGB_SAW_WORSE in
 * logic.h. One step of revert is enough: not a general undo stack, just the
 * one correction actually implicated in what was just described as worse
 * than what this same trial drew before it. Only ever called once the
 * caller has confirmed there is a correction to undo - see its own
 * `have_last_fix` check, which decides whether this trial's ladder has
 * anything to revert at all rather than this function deciding it. */
static void rgb_revert_worse(const char *id, pl_rgb_timing_t *t,
                             probe_candidate_t *trial,
                             const pl_rgb_timing_t *last_fix_t,
                             const probe_candidate_t *last_fix_trial)
{
    *t = *last_fix_t;
    *trial = *last_fix_trial;
    probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\",\"saw\":\"worse\",\"did\":"
                "\"reverted the last correction - a change that makes a bus "
                "with real pixels landing worse is evidence against itself\","
                "\"pclk_hz\":%d,\"size\":\"%dx%d\"}", id, t->pclk_hz,
                t->h_res, t->v_res);
}

/* The one thing this phase assumes is that a 45 kOhm pull is enough to move a
 * panel's colour input. Usually it is - they are high-impedance CMOS inputs -
 * but not always, and the exceptions are ordinary rather than exotic: a series
 * resistor, a level shifter with a bias of its own, a damping network at the
 * end of a long flex. Against any of those, 73 uA is not much. When that is
 * the case the panel scans and the glass does not change, which is exactly
 * indistinguishable from not scanning - the confusion this whole test exists
 * to remove, arriving through a different door.
 *
 * So "nothing" is not believed the first time it is said. One colour line from
 * each half is driven instead of pulled - two pins, at the same 5 mA, each
 * checked to actually follow before it is used - and the question is asked
 * once more. Two driven lines is a tenth of what a full trial commits, and it
 * moves two colour bits hard instead of sixteen softly.
 *
 * Once per run, not once per tuple. Whether a pull can move this panel's
 * inputs is a fact about the board, so the answer is reused: if driving was
 * what it took, every later tuple drives; if driving changed nothing either,
 * the pulls were never the problem and no later tuple pays for the question
 * again. That keeps the worst case one extra question rather than one per
 * tuple. @req HW-8
 */
static bool s_ctl_drive;        /* drive one line per half from now on */
static bool s_ctl_escalated;    /* the run's one escalation is spent */

/* The first line on this side that will actually follow a 5 mA drive, or -1.
 * Checking here rather than in the alternating loop is deliberate: a pin that
 * cannot be driven is found once, before a question is open, instead of being
 * discovered halfway through one. */
static int pick_driver(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])
            || probe_pin_struck(pins[i])) {
            continue;
        }
        if (probe_drive_checked(pins[i], 1) && probe_drive_checked(pins[i], 0)) {
            return i;
        }
        probe_release_one(pins[i]);
    }
    return -1;
}

/* One tuple, one question. Returns a pl_rgb_scan_t, or -1 when nothing was
 * driven and the reason was named. */
static int ctl_ask(const char *id, const signed char *sig, int w, int h,
                   const signed char *data, int n_data,
                   const char *const *state, pl_chip_t chip, unsigned pkgver,
                   unsigned long long spoken_for)
{
    int bad = -1;
    pl_rgb_ctl_t why = pl_rgb_control_check(sig, w, h, chip, pkgver, state,
                                            spoken_for, &bad);
    if (why != PL_RGB_CTL_OK) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb-control\","
                    "\"pin\":%d,\"msg\":\"%s\"}", id, bad,
                    pl_rgb_ctl_why(why));
        return -1;
    }
    for (int i = 0; i < 4; i++) {
        if (probe_pin_is_dangerous(sig[i])) {
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\","
                        "\"bus\":\"rgb-control\",\"pin\":%d,\"msg\":\"GPIO "
                        "%d is one this run has been told to leave alone\"}",
                        id, sig[i], sig[i]);
            return -1;
        }
    }

    int lo[MAX_PULL], hi[MAX_PULL], n_lo = 0, n_hi = 0;
    pl_rgb_control_split(data, n_data, sig, chip, pkgver, state, spoken_for,
                         lo, &n_lo, hi, &n_hi, MAX_PULL);
    if (n_lo == 0 || n_hi == 0) {
        /* Without both halves there is nothing to alternate, and a scanning
         * panel would look exactly like a dead one - which is the failure this
         * whole test is built to avoid, so it is refused rather than asked. */
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\","
                    "\"bus\":\"rgb-control\",\"low\":%d,\"high\":%d,"
                    "\"msg\":\"there is no usable colour line on one side of "
                    "the bus to pull against the other, so a panel that scanned "
                    "and one that did not would look the same - which is the "
                    "question being asked\"}", id, n_lo, n_hi);
        return -1;
    }

    /* The four pins are about to be handed to the LCD peripheral, which will
     * clock them faster than anything here can sample - so they are checked
     * while they are still ours. High, low, released. A control pin something
     * else is driving is the one fault that would otherwise arrive as "the
     * panel did not scan", which is the answer this phase exists to make mean
     * something. @req HW-8 */
    {
        int ctl[4] = {sig[0], sig[1], sig[2], sig[3]};
        announce("checking each control pin follows a drive, before the LCD "
                 "peripheral takes them and clocks them too fast to sample",
                 ctl, 4, 1);
        for (int i = 0; i < 4; i++) {
            if (probe_drive_checked(ctl[i], 1) && probe_drive_checked(ctl[i], 0)) {
                continue;
            }
            probe_release(ctl, 4);
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\","
                        "\"bus\":\"rgb-control\",\"pin\":%d,\"msg\":\"GPIO "
                        "%d would not follow a 5 mA drive, so something else "
                        "is on it. A pin that cannot be driven cannot carry a "
                        "sync signal either, and once the peripheral has it "
                        "there is no way to notice - it is clocked far faster "
                        "than this can sample.\"}", id, ctl[i], ctl[i]);
            return -1;
        }
        /* Handed over clean: the peripheral configures them itself. */
        probe_release(ctl, 4);
    }

    pl_rgb_timing_t t;
    if (pl_rgb_timing(w, h, &t) == PL_RGB_TIMING_NONE) {
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\","
                    "\"bus\":\"rgb-control\",\"msg\":\"%s\"}", id,
                    pl_rgb_ctl_why(PL_RGB_CTL_NO_SIZE));
        return -1;
    }
    probe_panel_rgb_timing(&t);

    probe_emitf("{\"t\":\"rgb_scan\",\"id\":\"%s\",\"pclk\":%d,\"de\":%d,"
                "\"hsync\":%d,\"vsync\":%d,\"driven\":4,\"pulled\":%d,"
                "\"size\":\"%dx%d\",\"pclk_hz\":%d,\"msg\":\"four pins "
                "driven, %d colour lines pulled and none driven. A panel scans "
                "on these four or on none, so one answer settles all four\"}",
                id, sig[3], sig[0], sig[2], sig[1], n_lo + n_hi,
                t.h_res, t.v_res, t.pclk_hz, n_lo + n_hi);

    if (!probe_panel_rgb_control(id, sig, w, h)) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"these four "
                    "pins would not start the rgb peripheral - moving on\"}", id);
        return -1;
    }
    probe_option_t opts[PL_RGB_SCAN_N];
    for (int i = 0; i < PL_RGB_SCAN_N; i++) {
        opts[i].value = pl_rgb_scan_value(i);
        opts[i].label = pl_rgb_scan_label(i);
    }

    int a = PL_RGB_SCAN_NOTHING;
    /* Two rungs at most: pulled, then - once in a run - two lines driven. */
    for (int rung = 0; rung < 2; rung++) {
        int d_lo = -1, d_hi = -1;
        if (rung == 1 || s_ctl_drive) {
            d_lo = pick_driver(lo, n_lo);
            d_hi = pick_driver(hi, n_hi);
            if (d_lo < 0 || d_hi < 0) {
                probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"no "
                            "colour line on one side of the bus will follow a "
                            "5 mA drive, so there is nothing to drive against "
                            "- staying with the pulls\"}", id);
                d_lo = d_hi = -1;
                if (rung == 1) {
                    break;
                }
            }
        }
        pull_start(lo, n_lo, hi, n_hi, d_lo, d_hi);

        a = PL_RGB_SCAN_AGAIN;
        for (int look = 0; look < 4 && a == PL_RGB_SCAN_AGAIN; look++) {
            /* "Show me again" costs nothing but another look: the alternation
             * runs for as long as the question is open, so there is nothing to
             * redraw and nothing that can fail while redrawing it. */
            a = probe_ask("rgb.scan", pl_rgb_scan_question(), PROBE_UI_BUTTONS,
                          opts, PL_RGB_SCAN_N, 120000);
        }
        pull_stop();
        if (a == PL_RGB_SCAN_AGAIN) {
            a = PL_RGB_SCAN_NOTHING;
        }

        if (rung == 1) {
            /* The escalation has been asked and answered. Either driving is
             * what this panel needs, or the pulls were never what was wrong. */
            s_ctl_drive = pl_rgb_scan_scanning(a);
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"%s\"}",
                        id, s_ctl_drive
                            ? "driving two colour lines is what this panel "
                              "needed, so every later control set is asked the "
                              "same way. That is a fact about the board - an "
                              "input behind a series resistor or a level "
                              "shifter - not about these four pins."
                            : "driving two colour lines changed nothing "
                              "either, so a weak pull was never what was "
                              "wrong here. Later control sets go back to "
                              "pulling, which costs the board less, and a "
                              "'nothing' from them is taken at face value.");
            break;
        }
        if (pl_rgb_scan_scanning(a) || a == PL_RGB_SCAN_STOP || s_ctl_drive
            || s_ctl_escalated) {
            break;      /* answered, stopped, or the question is already spent */
        }
        s_ctl_escalated = true;
        probe_emitf("{\"t\":\"rgb_drive\",\"id\":\"%s\",\"msg\":\"nothing "
                    "changed with the colour lines pulled. That may mean these "
                    "four pins are wrong - or it may mean a 45k pull is too "
                    "weak to move this panel's inputs, which happens with a "
                    "series resistor, a level shifter or a long flex in the "
                    "way. Those two look identical from here, so before "
                    "believing the first one: driving two of the colour lines "
                    "instead, at the same 5 mA, and asking once more. This is "
                    "asked once in a run, whatever the answer.\"}", id);
    }

    probe_panel_down();
    return a;
}

/* The phase: the map's own control tuple first, then the pixel clocks the
 * corpus has used that this map does not. Writes the index of whichever one
 * scanned - 0 for the map's own, k for alt[k-1] - or leaves it at -1.
 *
 * The map's own tuple is first whatever it scores, for the same reason a
 * matched board file is tried first: it is the specific claim being tested,
 * and everything else here is a prior. On a board the corpus does contain,
 * that makes the whole phase one question. */
static int ctl_phase(const probe_candidate_t *c, const int *alt, int n_alt,
                     const char *const *state, pl_chip_t chip, unsigned pkgver,
                     unsigned long long spoken_for, bool *stopped)
{
    const probe_rgb_control_t *corp = NULL;
    int asked = 0;
    *stopped = false;
    for (int k = 0; k <= n_alt; k++) {
        signed char sg[4] = {c->sig[0], c->sig[1], c->sig[2],
                             (signed char) (k ? alt[k - 1] : c->sig[3])};
        int seen = ctl_recall(sg);
        if (seen == CTL_SILENT) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"pclk %d "
                        "with DE %d, hsync %d, vsync %d was already put on the "
                        "glass this run and nothing happened - not asking "
                        "again\",\"pclk\":%d}", c->id, sg[3], sg[0], sg[2],
                        sg[1], sg[3]);
            continue;
        }
        if (seen == CTL_SCANS) {
            return k;
        }
        /* The map's own colour bus where it has one. Where it does not - and
         * ten corpus entries state signals with no data - the tuple's own
         * colour set stands in, which is a fact about the boards that share
         * those four pins rather than a guess about this one. */
        const signed char *data = c->data;
        int n_data = c->data_width;
        if (n_data < 8) {
            corp = ctl_corpus(sg);
            if (corp) {
                data = corp->data;
                n_data = corp->n_data;
            }
        }
        int w = c->width, h = c->height;
        if (w <= 0 || h <= 0) {
            corp = corp ? corp : ctl_corpus(sg);
            if (corp) { w = corp->width; h = corp->height; }
        }
        asked++;
        int a = ctl_ask(c->id, sg, w, h, data, n_data, state, chip, pkgver,
                        spoken_for);
        if (a == PL_RGB_SCAN_STOP) {
            *stopped = true;
            return -1;
        }
        if (a < 0) {
            asked--;                    /* not driven, so not a question */
            continue;
        }
        if (pl_rgb_scan_scanning(a)) {
            ctl_record(sg, CTL_SCANS);
            probe_emitf("{\"t\":\"control\",\"id\":\"%s\",\"pclk\":%d,"
                        "\"de\":%d,\"hsync\":%d,\"vsync\":%d,\"saw\":\"%s\","
                        "\"questions\":%d,\"msg\":\"this panel is scanning, so "
                        "all four of these are right at once - a pixel clock or "
                        "a DE on the wrong pin shows nothing at all. What is "
                        "left is which sixteen pins carry the colour and in "
                        "what order\"}", c->id, sg[3], sg[0], sg[2], sg[1],
                        pl_rgb_scan_value(a), asked);
            return k;
        }
        ctl_record(sg, CTL_SILENT);
    }
    return -1;
}

/* No candidate fitted, and the four pins are still a bounded question.
 *
 * This is the case the phase really unlocks. A shortlist that came out empty
 * on an S3 has, until now, meant one of two things and no way to tell them
 * apart: a bus this build cannot drive, or an rgb board whose wiring nobody
 * has published. The second is not rare - the corpus is 199 wirings out of a
 * market that has thousands - and it used to end the run.
 *
 * The four control pins do not need the wiring to be published. All 42 rgb
 * boards in the corpus record all four, and they make sixteen tuples; four of
 * those cover thirty boards. So this walks them in frequency order, four pins
 * at a time, and a hit names the clock and the syncs of a board that is in no
 * table anywhere.
 *
 * A hit is worth more than four pins, too. Fourteen of the fifteen tuples that
 * have a colour bus at all have a data SET of exactly sixteen pins across
 * every board that names them - 34 of the 39 complete entries - so what is
 * left after a hit is the ORDER of sixteen known pins, which the stripe
 * pattern reads off in a single draw. Tuples are ordered most-seen-first, ties
 * broken towards the tuples that share pins with the ones already tried, since
 * an unpublished board is likelier to be a variant of a published one than a
 * wholly new wiring.
 *
 * Returns the index of whichever tuple scanned, or -1. */
static int rgb_tuple_sweep(const char *const *state, pl_chip_t chip,
                           unsigned pkgver, unsigned long long spoken_for)
{
    if (!pl_bus_drivable(PL_BUS_RGB, chip)) {
        return -1;              /* the caller has already named the die */
    }
    if (probe_safe_mode()) {
        return -1;
    }
    if (!probe_backlight_verdict(NULL, NULL)) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the corpus's control tuples "
                    "would be swept here, and they are not: with no backlight "
                    "proved, 'is anything on the glass' is a question about the "
                    "lamp. That is a gap in this run rather than a fact about "
                    "the board\"}");
        return -1;
    }
    probe_emitf("{\"t\":\"rgb_sweep\",\"tuples\":%d,\"msg\":\"no map fitted. "
                "An rgb panel scans on four pins, and the reference set records "
                "all four on all 42 of its rgb boards as only %d distinct "
                "tuples - so which four this panel scans on is a bounded "
                "question even for a board that is in no table. Four pins at a "
                "time, most seen first\"}",
                (int) PROBE_RGB_CONTROL_COUNT, (int) PROBE_RGB_CONTROL_COUNT);
    if (!rgb_consent()) {
        return -1;
    }
    int asked = 0;
    for (size_t i = 0; i < PROBE_RGB_CONTROL_COUNT; i++) {
        const probe_rgb_control_t *r = &PROBE_RGB_CONTROL[i];
        signed char sg[4] = {r->de, r->vsync, r->hsync, r->pclk};
        if (ctl_recall(sg)) {
            continue;           /* a candidate already asked these four */
        }
        int a = ctl_ask("corpus control tuple", sg, r->width, r->height,
                        r->data, r->n_data, state, chip, pkgver, spoken_for);
        if (a == PL_RGB_SCAN_STOP) {
            return -1;
        }
        if (a < 0) {
            continue;           /* not driven, and the reason was named */
        }
        asked++;
        if (pl_rgb_scan_scanning(a)) {
            ctl_record(sg, CTL_SCANS);
            probe_emitf("{\"t\":\"control\",\"source\":\"corpus sweep\","
                        "\"pclk\":%d,\"de\":%d,\"hsync\":%d,\"vsync\":%d,"
                        "\"boards\":%d,\"size\":\"%dx%d\",\"colour_lines\":%d,"
                        "\"questions\":%d,\"saw\":\"%s\",\"msg\":\"this panel "
                        "scans on these four pins. No pin map fitted it, so "
                        "this is a board the reference set does not contain - "
                        "and its clock and both syncs and DE are now facts "
                        "rather than candidates. %d reference boards share "
                        "these four, and the %d colour lines listed below are "
                        "every pin any of them uses; what is left is which of "
                        "them, in what order\"}",
                        sg[3], sg[0], sg[2], sg[1], r->boards, r->width,
                        r->height, r->n_data, asked, pl_rgb_scan_value(a),
                        r->boards, r->n_data);
            probe_emitf("{\"t\":\"boardfile\",\"id\":\"unknown rgb board\","
                        "\"controller\":\"none - an rgb panel has no "
                        "controller\",\"bus\":\"rgb\",\"partial\":true,"
                        "\"de\":%d,\"vsync\":%d,\"hsync\":%d,\"pclk\":%d,"
                        "\"colour_candidates\":[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
                        "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d]}",
                        sg[0], sg[1], sg[2], sg[3],
                        r->data[0], r->data[1], r->data[2], r->data[3],
                        r->data[4], r->data[5], r->data[6], r->data[7],
                        r->data[8], r->data[9], r->data[10], r->data[11],
                        r->data[12], r->data[13], r->data[14], r->data[15],
                        r->data[16], r->data[17], r->data[18], r->data[19]);
            return (int) i;
        }
        ctl_record(sg, CTL_SILENT);
    }
    probe_emitf("{\"t\":\"note\",\"asked\":%d,\"msg\":\"none of the "
                "reference set's control tuples put anything on the glass. "
                "That is a real negative about four pins at a time, not a "
                "shortlist running out - and what it leaves open is a board "
                "whose clock and syncs are on pins no rgb design in the corpus "
                "has ever used, or a panel whose colour inputs hold against a "
                "45 kOhm pull\"}", asked);
    return -1;
}

/* `fitted` gets the map as it was actually driven, which is not always the map
 * that was handed in.
 *
 * The pixel-clock retry moves one pin, and the band ladder can exchange DE and
 * VSYNC; both were being reported to the operator as the candidate's declared
 * wiring. That was a real defect rather than a tidiness one - the boardfile
 * line is what gets pasted into boards/ and carried to the flasher, so a run
 * that drew with the clock on GPIO 0 was handing over a file saying GPIO 42,
 * and the next person would flash a board that stays black. Found by a run on
 * the 7" board, which is exactly that case: the corpus map says pclk 42 and
 * nothing appeared until the retry moved it to 0. */
static rgb_try_t try_rgb(const probe_candidate_t *c,
                         const char *const *state, pl_chip_t chip,
                         unsigned pkgver, unsigned long long spoken_for,
                         bool *lamp_known, bool *bl_late,
                         probe_candidate_t *fitted)
{
    *fitted = *c;
    int seed_w, seed_h;
    rgb_seed_dims(c, &seed_w, &seed_h);
    pl_rgb_timing_t t;
    pl_rgb_timing_src_t src = pl_rgb_timing(seed_w, seed_h, &t);
    if (src == PL_RGB_TIMING_NONE) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"this rgb map states "
                    "no panel resolution. On a bus with no controller the "
                    "resolution is not a detail of the driver, it IS the driver "
                    "- so there is nothing to send and this map is skipped\"}",
                    c->id);
        return RGBT_REFUSED;
    }

    /* Every pin this map wants, checked one at a time before any of them
     * moves. The scorer has already refused pins the chip reserves and pins an
     * answer or a scan claimed; what it does not check, because it is only
     * ever evidence for spi and i80, is a pin measurement caught something
     * *driving*. Putting a pixel clock onto a live output is a short at
     * megahertz rather than a test, and this is the one bus where twenty of
     * them go out at once. */
    int pins[21];
    int npins = rgb_pins(c, pins);
    char cautions[192] = "";
    for (int i = 0; i < npins; i++) {
        int p = pins[i];
        if (probe_pin_is_dangerous(p) || pl_pin_reserved(chip, pkgver, p)) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"GPIO %d is "
                        "reserved by this chip and this map needs it - not "
                        "driven\",\"pin\":%d}", c->id, p, p);
            return RGBT_REFUSED;
        }
        if ((spoken_for >> p) & 1ULL) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"GPIO %d is "
                        "already accounted for by something this run "
                        "identified - not driven\",\"pin\":%d}", c->id, p, p);
            return RGBT_REFUSED;
        }
        /* Two measured words mean "something is driving this": `active`, a
         * pin that changed level while a pull was held, and `unstable`, a pin
         * whose two readings came back inverted - which nothing passive can
         * do. Both are refused, and only on this bus: loading is evidence on
         * spi and i80 and PROBING.md section 4 is emphatic that it ranks
         * rather than decides. It decides here because the consequence is
         * different - twenty outputs against one, at a clock. */
        if (state[p] && (!strcmp(state[p], "active")
                         || !strcmp(state[p], "unstable"))) {
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"rgb\","
                        "\"pin\":%d,\"state\":\"%s\",\"msg\":\"GPIO %d "
                        "measured as %s, which means something else is driving "
                        "it. Two outputs on one pin is a short rather than a "
                        "glitch, and this map wants that pin\"}",
                        c->id, p, state[p], p, state[p]);
            return RGBT_REFUSED;
        }
        const char *care = probe_pin_caution(p);
        if (care && strlen(cautions) < sizeof(cautions) - 24) {
            char one[24];
            snprintf(one, sizeof(one), "%s%d", cautions[0] ? "," : "", p);
            strlcat(cautions, one, sizeof(cautions));
        }
    }

    /* The pixel clock, and its alternatives. Declared first, always - the
     * corpus is evidence and this map is the specific claim being tested. */
    static int freq_pins[24];
    int n_freq = 0;
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && n_freq < 24; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "pclk") == 0) {
            freq_pins[n_freq++] = PROBE_PIN_FREQ[f].pin;
        }
    }
    int alt[PL_RGB_PCLK_TRIES];
    int n_alt = pl_rgb_pclk_alternatives(c->sig, c->data, c->data_width, chip,
                                         pkgver, state, spoken_for, freq_pins,
                                         NULL, n_freq, alt, PL_RGB_PCLK_TRIES);

    /* What is about to happen, as data, before the question that authorises
     * it. GPIO0 turns up here often and legitimately - it is a real pixel
     * clock on real boards - and driving a strap on a running chip is safe;
     * what is not safe is trusting it as an input, and nothing here does. */
    probe_emitf("{\"t\":\"rgb_plan\",\"id\":\"%s\",\"pins\":%d,\"pclk\":%d,"
                "\"de\":%d,\"vsync\":%d,\"hsync\":%d,\"size\":\"%dx%d\","
                "\"timing\":\"%s\",\"pclk_hz\":%d,\"fb_bytes\":%d,"
                "\"alternatives\":%d,\"straps\":[%s]}",
                c->id, npins, c->sig[3], c->sig[0], c->sig[1], c->sig[2],
                t.h_res, t.v_res,
                src == PL_RGB_TIMING_TABLE ? "a shipped configuration for this "
                                             "resolution"
                                           : "computed from the resolution",
                t.pclk_hz, t.h_res * t.v_res * 2, n_alt, cautions);

    if (!rgb_consent()) {
        return RGBT_REFUSED;
    }


    probe_option_t saw_opts[PL_RGB_SAW_N];
    for (int i = 0; i < PL_RGB_SAW_N; i++) {
        saw_opts[i].value = pl_rgb_saw_value(i);
        saw_opts[i].label = pl_rgb_saw_label(i);
    }
    /* The lamp answers are last so trimming them leaves every other index
     * alone; once the lamp is known there is nothing for either to do. */
    size_t nsaw = *lamp_known ? PL_RGB_SAW_DARK : PL_RGB_SAW_N;

    /* The four control pins, before the sixteen colour ones.
     *
     * This is where the pixel-clock ladder used to live: "nothing at all" is
     * the signature of a clock on the wrong pin, so the map was retried with
     * the clock moved - and each retry was another twenty-pin trial. The same
     * question is answered here on four pins, so the ladder costs four-pin
     * questions and the trial below runs once, on the set that scanned.
     *
     * It needs a lamp to be worth asking. "Is anything on the glass" answered
     * about an unlit panel is a statement about the lamp, and this bus has no
     * way to tell the difference - so with no verdict yet the phase stands
     * aside and the full trial runs, which carries the two lamp answers and
     * can go back and find one. Every map after that gets the phase. */
    bool ctl_ran = false, ctl_stopped = false;
    int ctl_k = -1;
    if (probe_safe_mode()) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"safe mode is "
                    "on, so the four-pin scan test is not run - it needs pulls "
                    "on the colour lines to make a scanning panel look "
                    "different from a dead one\"}", c->id);
    } else if (!probe_backlight_verdict(NULL, NULL)) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"no backlight "
                    "has been proved yet, so 'is anything on the glass' would "
                    "be a question about the lamp rather than about these four "
                    "pins. Going straight to the full map, which can say the "
                    "lamp came on and send the run back for it\"}", c->id);
    } else {
        ctl_ran = true;
        ctl_k = ctl_phase(c, alt, n_alt, state, chip, pkgver, spoken_for,
                          &ctl_stopped);
        if (ctl_stopped) {
            return RGBT_STOP;
        }
        if (ctl_k < 0) {
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"alternatives\":%d,"
                        "\"msg\":\"nothing appeared on the glass for any of the "
                        "%d control sets this map allows, with the colour lines "
                        "pulled high and low against each other. A panel scans "
                        "on those four pins or on none, so the sixteen were "
                        "never driven - this map cost four pins rather than "
                        "twenty\"}", c->id, n_alt + 1, n_alt + 1);
            return RGBT_NOTHING;
        }
    }

    probe_candidate_t trial = *c;
    trial.width = (int16_t) t.h_res;
    trial.height = (int16_t) t.v_res;
    /* One pass where the phase named the clock, the old ladder where it did
     * not run at all. */
    int k_lo = ctl_ran ? ctl_k : 0;
    int k_hi = ctl_ran ? ctl_k : n_alt;
    for (int k = k_lo; k <= k_hi; k++) {
        if (k > 0) {
            trial.sig[3] = (int8_t) alt[k - 1];
            /* Back to the seed (the box/listing hint if one was given, else
             * the map's own declared size). Nothing appeared, so nothing was
             * described and no correction was earned - but a lamp detour can
             * have left the ladder part-way up, and carrying that into a
             * different pin's trial would attribute one map's correction to
             * another's clock. */
            (void) pl_rgb_timing(seed_w, seed_h, &t);
            trial.width = (int16_t) t.h_res;
            trial.height = (int16_t) t.v_res;
            probe_emitf("{\"t\":\"rgb_pclk\",\"id\":\"%s\",\"msg\":\"%s GPIO "
                        "%d - the corpus's next most common pixel clock that "
                        "this map does not already use\",\"pclk\":%d,"
                        "\"was\":%d,\"proved\":%s}", c->id,
                        ctl_ran
                          ? "the four-pin scan test found this panel scanning "
                            "with the clock moved, so the map's own clock pin "
                            "is the one thing wrong with it. Driving the full "
                            "map with the clock on"
                          : "nothing at all appeared, which on this bus means "
                            "one thing far more often than anything else: no "
                            "pixel clock, so nothing was shifted. Retrying the "
                            "same map with the clock on",
                        alt[k - 1], alt[k - 1], c->sig[3],
                        ctl_ran ? "true" : "false");
        }
        /* Every correction rebuilds the bus, because on this bus the timing is
         * the driver. Bounded, because each rung costs a question.
         *
         * Two counters rather than one, because there are two ladders and they
         * are spent independently: the generic one pl_rgb_correct walks, and
         * the one a scrolling band gets, which starts with the declared
         * size's own timing rather than with a polarity. A step that costs
         * neither - the lamp detour - consumes no rung of either. */
        int fix = 0, band = 0;
        /* The state right before the most recently applied correction, so a
         * "worse" answer can undo exactly that one step - not a general undo
         * stack, just the one rung PROBING.md's evidence says is worth
         * backing off. Unread until `have_last_fix` is set (rgb_note_fix,
         * always together with it), so left uninitialised rather than
         * copied from `t`/`trial` for no reason. `prev_saw` is what the
         * operator last actually described (never WORSE/BETTER/AGAIN
         * themselves), so "better" can mean something: keep climbing the
         * same ladder rather than asking for a fresh word for the same
         * picture. All three reset with `trial` at the top of each `k`
         * (pclk) pass, same as `fix`/`band`. */
        pl_rgb_timing_t last_fix_t;
        probe_candidate_t last_fix_trial;
        bool have_last_fix = false;
        int prev_saw = -1;
        for (int step = 0; step <= PL_RGB_CORRECTIONS + PL_RGB_BAND_RUNGS + 1;
             step++) {
            probe_panel_rgb_timing(&t);
            if (!probe_panel_up_candidate(&trial) || !probe_bars()) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not "
                            "initialise - moving on\",\"id\":\"%s\"}", c->id);
                return RGBT_REFUSED;
            }
            int saw;
            do {
                saw = probe_ask("rgb.saw", pl_rgb_saw_question(),
                                PROBE_UI_BUTTONS, saw_opts, nsaw, 120000);
                if (saw == PL_RGB_SAW_AGAIN && !probe_bars()) {
                    break;
                }
            } while (saw == PL_RGB_SAW_AGAIN);

            if (saw < 0 || saw == PL_RGB_SAW_STOP) {
                return RGBT_STOP;
            }
            if (saw == PL_RGB_SAW_AGAIN) {
                /* The redraw itself failed, so the loop above gave up rather
                 * than the operator. Falling through from here would reach the
                 * "something is on the glass" branch below and turn a panel
                 * that stopped accepting pixels into a verdict. */
                probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the "
                            "panel stopped accepting draws part-way through, so "
                            "there is nothing to be described - not a judgement "
                            "on this map\"}", c->id);
                return RGBT_REFUSED;
            }
            /* Trusted as the trigger for whatever happens next only once it
             * survives being asked again - see rgb_ask_saw_confirmed. */
            saw = rgb_ask_saw_confirmed(saw_opts, nsaw, saw);
            if (saw == PL_RGB_SAW_AGAIN) {
                probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the panel "
                            "stopped accepting draws while confirming the last "
                            "answer, so there is nothing to be described - not "
                            "a judgement on this map\"}", c->id);
                return RGBT_REFUSED;
            }
            if (saw == RGB_SAW_UNSTABLE) {
                return RGBT_UNSTABLE;
            }
            if (saw < 0 || saw == PL_RGB_SAW_STOP) {
                return RGBT_STOP;
            }
            if (saw == PL_RGB_SAW_STRIPES) {
                *fitted = trial;
                return RGBT_DREW;
            }
            if (saw == PL_RGB_SAW_COLOURS) {
                /* Pixels are landing where they were addressed, which settles
                 * pclk, DE, both syncs and the whole timing at once. Only the
                 * order of the sixteen colour lines is left, and the corpus
                 * warns about exactly that: its rgb data[] channel labels
                 * disagree between sources for the same board. This is a
                 * verdict with a known cosmetic fault, not a failure. */
                *fitted = trial;
                return RGBT_CLOSE;
            }
            if (saw == PL_RGB_SAW_WORSE) {
                /* Worse than what, though - on the very first question of a
                 * trial no correction has been applied yet, and ending the
                 * trial here would burn one of the whole run's few rgb
                 * attempts (PL_RGB_CANDIDATE_BUDGET) for a misclick with zero
                 * diagnostic value. Same shape as BETTER's own "nothing to
                 * compare against yet" case just below: note it and keep
                 * asking, rather than treat it as this candidate's answer. */
                if (!have_last_fix) {
                    probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"worse "
                                "than what, though - no correction has been "
                                "applied to this map yet this trial, so there "
                                "is nothing to revert\"}", c->id);
                    continue;
                }
                rgb_revert_worse(c->id, &t, &trial, &last_fix_t,
                                 &last_fix_trial);
                *fitted = trial;
                return RGBT_SPENT;
            }
            if (saw == PL_RGB_SAW_BETTER) {
                /* Not a symptom of its own - a direction. Re-drive whatever
                 * ladder was actually improving rather than asking the
                 * operator to find a fresh word for the same picture. */
                if (prev_saw < 0) {
                    probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"better "
                                "than what, though - nothing has been "
                                "described about this map yet this trial\"}",
                                c->id);
                    continue;
                }
                saw = prev_saw;
            }
            if (saw == PL_RGB_SAW_DARK) {
                int bp = c->sig[pl_backlight_slot(PL_BUS_RGB)];
                probe_emitf("{\"t\":\"note\",\"msg\":\"the panel went dark while "
                            "%s was being driven. That is evidence about the "
                            "lamp, not about this map - so no verdict comes "
                            "from it. Taking the map down, which hands GPIO %d "
                            "back.\",\"id\":\"%s\",\"names\":%d}",
                            c->id, bp, c->id, bp);
                probe_panel_down();
                int known = -1;
                if (!probe_backlight_verdict(&known, NULL)
                    && probe_backlight_retry("the screen went dark while an rgb "
                                             "map was being driven, so a pin "
                                             "this trial drove controls the "
                                             "lamp", bp)) {
                    *lamp_known = true;
                    *bl_late = true;
                }
                return RGBT_LAMP;
            }
            if (saw == PL_RGB_SAW_BACKLIGHT) {
                int bp = c->sig[pl_backlight_slot(PL_BUS_RGB)];
                probe_emitf("{\"t\":\"note\",\"msg\":\"the panel lit while %s "
                            "was being driven. Taking it down and finding which "
                            "of the %d pins it was.\",\"id\":\"%s\","
                            "\"names\":%d}", c->id, npins, c->id, bp);
                probe_panel_down();
                if (probe_backlight_retry("the operator reported the backlight "
                                          "coming on during an rgb trial", bp)) {
                    *lamp_known = true;
                    *bl_late = true;
                }
                nsaw = PL_RGB_SAW_DARK;     /* bounded to once a run */
                /* This costs no rung of either correction ladder: nothing
                 * about the timing was described, and the question that was
                 * answered was about the lamp. Bounded anyway, because the
                 * option is gone from the list now and cannot be chosen
                 * twice. */
                continue;                   /* draw it again and ask again */
            }
            if (saw == PL_RGB_SAW_NOTHING) {
                break;                      /* the pixel clock, next */
            }
            /* Something is on the glass, which already proves more than any
             * spi or i80 trial can prove short of a verdict: the clock is on
             * the right pin, DE is on the right pin, and sixteen colour lines
             * are landing somewhere. Correct what was described. */
            prev_saw = saw;    /* a real description, not WORSE/BETTER itself -
                                * what a later "better" re-drives */
            const char *what = NULL;

            /* A band scrolling through a lit screen gets its own ladder, and
             * it starts with the declared size's own timing.
             *
             * Measured on the 7" board: the corpus map declares 480x272 and
             * the glass is 800x480, and what that looked like was a white
             * field with a black/white band scrolling top to bottom. Sync is
             * present - something is being clocked and displayed - and the
             * frame geometry is wrong, which is a size before it is a
             * polarity. Going to the DE idle level first, which is what the
             * generic ladder does, is what produced that state and could not
             * get out of it.
             *
             * But a band is also what the RIGHT resolution with a wrong
             * porch looks like, and abandoning the declared size for an
             * alternate one - without ever trying its own porches - never
             * tested that theory. So the porches this map already declares
             * get a real trial first, before the size itself is doubted. */
            if (saw == PL_RGB_SAW_BAND && band < PL_RGB_BAND_RUNGS) {
                pl_rgb_band_t rung = pl_rgb_band_rung(band);
                if (rung == PL_RGB_BAND_PORCH) {
                    rgb_note_fix(&last_fix_t, &last_fix_trial, &have_last_fix,
                                &t, &trial);
                    pl_rgb_band_porch(&t, band, &what);
                    band++;
                    trial.width = (int16_t) t.h_res;
                    trial.height = (int16_t) t.v_res;
                    probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\","
                                "\"saw\":\"band\",\"attempt\":%d,"
                                "\"did\":\"%s\",\"pclk_hz\":%d,"
                                "\"size\":\"%dx%d\"}",
                                c->id, band, what, t.pclk_hz, t.h_res,
                                t.v_res);
                    continue;
                }
                int nw = 0, nh = 0;
                if (rung == PL_RGB_BAND_SIZE
                    && pl_rgb_other_size(c->width, c->height,
                                         band - PL_RGB_BAND_PORCH_RUNGS, &nw,
                                         &nh)) {
                    /* Reseed from the new size rather than editing the porches
                     * of the old one: on this bus the resolution IS the driver,
                     * and 800x480 wants a different back porch from 480x272 -
                     * which is a fact the seed table already carries. */
                    rgb_note_fix(&last_fix_t, &last_fix_trial, &have_last_fix,
                                &t, &trial);
                    band++;
                    (void) pl_rgb_timing(nw, nh, &t);
                    trial.width = (int16_t) t.h_res;
                    trial.height = (int16_t) t.v_res;
                    probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\","
                                "\"saw\":\"band\",\"attempt\":%d,\"did\":\"the "
                                "map's declared %dx%d is what a harvested "
                                "project built for, not what the glass is - "
                                "retried as %dx%d, the corpus's next most "
                                "common rgb panel\",\"pclk_hz\":%d,"
                                "\"size\":\"%dx%d\"}",
                                c->id, band, c->width, c->height, nw, nh,
                                t.pclk_hz, t.h_res, t.v_res);
                    continue;
                }
                if (rung == PL_RGB_BAND_SIZE) {
                    /* No size left to try. Skip to the rung that is not a
                     * size - as an attempt index, not as the enum value, which
                     * are two different numbers and mixing them left the swap
                     * rung re-entering itself. */
                    band = PL_RGB_BAND_PORCH_RUNGS + PL_RGB_BAND_SIZE_RUNGS;
                    rung = pl_rgb_band_rung(band);
                }
                if (rung == PL_RGB_BAND_DE_VSYNC) {
                    /* A change to the pin map, not to the timing, which is why
                     * pl_rgb_correct cannot make it. Measured: this board's
                     * corpus entry says de 40 / vsync 41 and the file derived
                     * from its schematic says de 41 / vsync 40. With the two
                     * exchanged the panel still scans, because both pins carry
                     * a real signal - so this shows as a band and never as
                     * nothing, and it is the reason the four-pin scan phase
                     * cannot separate them either. */
                    rgb_note_fix(&last_fix_t, &last_fix_trial, &have_last_fix,
                                &t, &trial);
                    band++;
                    int8_t was_de = trial.sig[0];
                    trial.sig[0] = trial.sig[1];
                    trial.sig[1] = was_de;
                    probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\","
                                "\"saw\":\"band\",\"attempt\":%d,\"did\":\"DE "
                                "and VSYNC exchanged - both carry a real signal "
                                "either way round, so this is the fault that "
                                "scans and still shows no picture\",\"de\":%d,"
                                "\"vsync\":%d}", c->id, band, trial.sig[0],
                                trial.sig[1]);
                    continue;
                }
                band = PL_RGB_BAND_RUNGS;   /* on to the polarities, below */
            }

            pl_rgb_timing_t pre_fix_t = t;
            probe_candidate_t pre_fix_trial = trial;
            if (fix < PL_RGB_CORRECTIONS
                && pl_rgb_correct(&t, (pl_rgb_saw_t) saw, fix, &what)) {
                /* A correction may change the active size, and on this bus the
                 * frame buffer IS that size - so the map the strips are drawn
                 * against has to move with it. Leaving them apart would draw
                 * an 800-pixel row into a 480-pixel buffer, which the driver
                 * clips, and the operator would then be describing a picture
                 * that was cropped by us rather than by the panel. */
                rgb_note_fix(&last_fix_t, &last_fix_trial, &have_last_fix,
                            &pre_fix_t, &pre_fix_trial);
                trial.width = (int16_t) t.h_res;
                trial.height = (int16_t) t.v_res;
                fix++;
                probe_emitf("{\"t\":\"rgb_fix\",\"id\":\"%s\",\"saw\":\"%s\","
                            "\"attempt\":%d,\"did\":\"%s\",\"pclk_hz\":%d,"
                            "\"size\":\"%dx%d\"}",
                            c->id, pl_rgb_saw_value(saw), fix, what,
                            t.pclk_hz, t.h_res, t.v_res);
                continue;
            }
            /* The ladder is spent and a picture is still there. That is a
             * finding, not a failure: the pin map is right and this build's
             * generic timing is not good enough for this glass. Reporting it
             * as "nothing fitted" would throw away the only hard fact the run
             * has - but it is a guess, not a verdict, which is why this is
             * RGBT_SPENT and not RGBT_CLOSE: the caller falls through to the
             * next candidate before accepting it, see probe_discover. */
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"saw\":\"%s\","
                        "\"msg\":\"pixels are reaching the panel and the timing "
                        "corrections this build knows have run out. The pin map "
                        "is right - a wrong pixel clock or DE pin shows nothing "
                        "at all - and what is left is a timing number nobody has "
                        "written down for this panel\"}",
                        c->id, pl_rgb_saw_value(saw));
            *fitted = trial;
            return RGBT_SPENT;
        }
        probe_panel_down();
    }
    if (ctl_ran) {
        /* This is a different result from "nothing appeared", and the
         * difference is the whole point of asking the four pins first. The
         * panel scanned a moment ago on these exact four, at this exact
         * timing, so the clock, DE and both syncs are right and the frame is
         * being drawn. Sixteen colour lines went out and the glass stayed
         * black, which means those sixteen pins are the wrong sixteen - a
         * statement about the colour bus, which used to be indistinguishable
         * from a statement about the clock. */
        probe_emitf("{\"t\":\"control\",\"id\":\"%s\",\"pclk\":%d,\"de\":%d,"
                    "\"hsync\":%d,\"vsync\":%d,\"colour_lines\":false,"
                    "\"msg\":\"these four pins scan this panel and the sixteen "
                    "this map names put nothing on it. The control set is a "
                    "finding worth writing down; the colour bus is not this "
                    "map's\"}", c->id, trial.sig[3], c->sig[0], c->sig[2],
                    c->sig[1]);
        *fitted = trial;
        return RGBT_CONTROL;
    }
    return RGBT_NOTHING;
}

/* @req HW-22
 * RGBT_SPENT/RGBT_UNSTABLE: a real finding, not a verdict. Remembers the
 * first candidate to run its ladder out with a real picture still on it
 * (bounded by verdict_agrees, the same gate the real acceptance path uses),
 * so probe_discover's last-resort fallback has something to accept if
 * nothing stronger ever turns up - see the `rgb_gaveup_*` locals there. */
static void rgb_note_gaveup(rgb_try_t r, const probe_candidate_t *c,
                            const probe_candidate_t *fitted,
                            const probe_board_t *matched, bool *have,
                            probe_candidate_t *out_fitted,
                            const probe_candidate_t **out_c)
{
    if (r == RGBT_SPENT && !*have && verdict_agrees(c, matched)) {
        *have = true;
        *out_fitted = *fitted;
        *out_c = c;
    }
    probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"%s - not accepted "
                "yet; trying the next ranked candidate before settling for a "
                "guess\"}", c->id,
                r == RGBT_SPENT
                  ? "this map's correction ladder ran out with a picture "
                    "still there"
                  : "the same question, asked twice, got two different "
                    "answers about this map");
}

/* @req HW-22
 * Emits the verdict and boardfile lines for an rgb candidate the run is
 * accepting - either a real one (stripes, or the colours-only soft success)
 * or the run's last resort: every candidate the rgb budget allowed ran its
 * ladder out without either, and this is the best guess any of them reached.
 * Shared by both call sites in probe_discover so the same fields cannot end
 * up described two different ways.
 *
 * `confirmed` is the whole point: an operator, and a future automated
 * caller, can tell "verified working" apart from "gave up, best guess only"
 * from this one field, which today's behaviour could not do at all - a
 * candidate whose correction ladder simply ran out was accepted exactly like
 * a confirmed one and both looked identical in the output. */
static bool rgb_accept(const probe_candidate_t *c,
                       const probe_candidate_t *fitted, bool exact,
                       bool confirmed)
{
    probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\",\"controller\":\"%s\","
                "\"exact\":%s,\"confidence\":\"%s\",\"note\":\"%s\"}",
                c->id, c->controller, exact ? "true" : "false",
                confirmed ? "confirmed" : "weak",
                !confirmed
                  ? "the rgb discovery budget ran out before any candidate "
                    "this run tried reached a confirmed picture - this is the "
                    "best guess this run found, not a verified board, and it "
                    "needs to be confirmed before it is trusted"
                  : exact
                    ? "the stripes are there and in the right colours - the "
                      "pixel clock, DE, both syncs, the timing and the order "
                      "of all sixteen colour lines are right, and on this "
                      "bus every one of those would have shown a different "
                      "fault"
                    : "pixels are landing where they were addressed, so the "
                      "pin map is the board - a wrong pixel clock or DE shows "
                      "nothing at all. What is left is colour order or a "
                      "timing number, neither of which is a wiring fault");
    probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                "\"bus\":\"rgb\",\"also_known_as\":\"%s\",\"de\":%d,"
                "\"vsync\":%d,\"hsync\":%d,\"pclk\":%d,\"backlight\":%d,"
                "\"data\":[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d]}",
                c->id, c->controller, c->aliases, fitted->sig[0],
                fitted->sig[1], fitted->sig[2], fitted->sig[3], fitted->sig[4],
                fitted->data[0], fitted->data[1], fitted->data[2],
                fitted->data[3], fitted->data[4], fitted->data[5],
                fitted->data[6], fitted->data[7], fitted->data[8],
                fitted->data[9], fitted->data[10], fitted->data[11],
                fitted->data[12], fitted->data[13], fitted->data[14],
                fitted->data[15]);
    if (memcmp(fitted->sig, c->sig, sizeof(c->sig))
        || fitted->width != c->width || fitted->height != c->height) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"and the pin map "
                    "above is not the one that was ranked: this run corrected "
                    "it while driving it. The corpus says pclk %d, DE %d, "
                    "vsync %d, %dx%d; what drew is pclk %d, DE %d, vsync %d, "
                    "%dx%d. The corrected one is the board\","
                    "\"corpus_pclk\":%d,\"pclk\":%d}",
                    c->id, c->sig[3], c->sig[0], c->sig[1], c->width,
                    c->height, fitted->sig[3], fitted->sig[0], fitted->sig[1],
                    fitted->width, fitted->height, c->sig[3], fitted->sig[3]);
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"the timing above is this build's, "
                "not this board's - it was seeded from the resolution and "
                "corrected from what you described. Only 2 of the 42 rgb "
                "boards in the reference set say anything about timing at "
                "all, so it is worth writing down beside this pin map\"}");
    return true;
}

bool probe_discover(void)
{
    if (PROBE_CANDIDATE_COUNT == 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no candidate pin maps compiled in\"}");
        return false;
    }
    probe_panel_down();
    /* Consent is per run, not per process: a second `discover` is a second
     * decision, and carrying the first one forward would be answering for
     * somebody. */
    s_rgb_asked = false;
    s_rgb_allowed = false;
    s_ctl_n = 0;
    s_rgb_size_asked = false;
    s_rgb_size_hint_w = 0;
    s_rgb_size_hint_h = 0;
    s_rgb_attempts = 0;

    /* Before anything is measured, driven or asked: does the run already know
     * what this is, and is it something this build cannot drive at all?
     *
     * This check costs nothing and is first for that reason. The alternative -
     * and what happened on the 7" board - is a full inventory, a backlight
     * search over nineteen pins in both polarities, six trials and about
     * twenty questions, ending in a verdict naming a 240x240 SPI panel on an
     * 800x480 RGB board. None of that attention buys anything once the bus is
     * known to be out of reach. */
    int mb_sda = -1, mb_scl = -1, mb_count = 0;
    (void) probe_last_i2c_bus(&mb_sda, &mb_scl);
    const probe_board_t *matched = matched_board_file(mb_sda, mb_scl, &mb_count);
    int ref_count = 0;
    const probe_ref_board_t *ref = matched_ref_board(mb_sda, mb_scl, &ref_count);
    if (mb_count > 1) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d board files share this touch "
                    "bus, so no single one of them is a fact about this board - "
                    "ranking against the corpus instead\"}", mb_count);
    }
    if (matched && file_states_pins(matched)
        && !pl_bus_drivable((pl_bus_t) matched->bus, probe_chip_kind())) {
        /* The refusal has narrowed, and narrowing it is the whole change.
         *
         * It used to say "this build can only drive spi and i80", which was
         * true when it was written and is now true only on a classic ESP32.
         * What has not changed is when it fires: on exact evidence, a board
         * file this run matched, never on a comparison of scores. What it says
         * is now the reason this particular die cannot reach that bus. */
        probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                    "\"panel\":\"%dx%d\",\"controller\":\"%s\","
                    "\"msg\":\"this board matched its own board file, which "
                    "states a %s panel, and %s. There is no map in the candidate "
                    "set that could be right, so ranking them would be choosing "
                    "the best of the wrong answers.\"}",
                    matched->id, pl_bus_name((pl_bus_t) matched->bus),
                    matched->width, matched->height, matched->controller,
                    pl_bus_name((pl_bus_t) matched->bus),
                    pl_bus_undrivable_why((pl_bus_t) matched->bus,
                                          probe_chip_kind()));
        report_board_file(matched);
        probe_emitf("{\"t\":\"note\",\"msg\":\"that is a result, not a failure: "
                    "the board is identified and the reason it cannot be brought "
                    "up here is named. An rgb panel is driven from the S3's "
                    "LCD_CAM peripheral, which this die does not have - the same "
                    "board on an S3 build would be attempted rather than "
                    "refused.\"}");
        return false;
    }

    probe_emitf("{\"t\":\"disclaimer\",\"msg\":\"This drives GPIO pins on hardware "
                "it has not identified. It refuses pins the chip reserves and "
                "pins measurement says something else is driving, and asks "
                "before the first one - but it is still a guess made with a "
                "soldering-iron-free hand on someone else's board design. Do "
                "not run it on hardware you cannot afford to lose.\"}");
    /* The strength claim used to be part of that sentence and is now its own,
     * because it stopped being true of everything. The backlight search does
     * drive at the weakest setting; an rgb trial hands twenty pins to the
     * LCD_CAM peripheral, which drives them at the default and at a clock. A
     * disclaimer that is inaccurate about the largest risk in the run is worse
     * than one that names it, so the rgb path asks again on its own terms. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search drives one pin "
                "at a time, or a small group, at the weakest drive strength. An "
                "rgb pin map is different in kind - about 20 pins held "
                "continuously at a pixel clock - so it asks for its own consent "
                "when it comes to one, and never before saying which pins.\"}");

    /* 1 - measure every pin once, so 152 candidates cost one sweep. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"inventory\",\"doing\":\"measuring every "
                "usable pin once, so the whole corpus can be scored against it\"}");
    /* Pins already accounted for by something we have positively identified.
     * A live I2C device on a pin is proof no panel signal shares it - the
     * strongest elimination available, and it costs nothing because the scan
     * already ran. */
    uint64_t spoken_for = 0;
    /* Which answer or measurement claimed each pin. Reporting all of these as
     * "a pin you named as a header" told one operator to re-run without an
     * answer they never gave - the pins had come from the I2C scan. */
    uint64_t claimed_by_header = 0, claimed_by_i2c = 0, claimed_by_finger = 0;
    /* Pins a touch controller drives. Kept apart from spoken_for because the
     * backlight search deliberately ignores that - a backlight enable is
     * often on a header - but must not ignore this: a touch INT line is an
     * output, usually idle high through a pull-up, which is exactly the
     * signature the search accepts. Driving it fights a real driver. */
    uint64_t touch_driven = 0;
    int bus_sda = -1, bus_scl = -1;
    if (probe_last_i2c_bus(&bus_sda, &bus_scl)) {
        spoken_for |= (1ULL << bus_sda) | (1ULL << bus_scl);
        claimed_by_i2c |= (1ULL << bus_sda) | (1ULL << bus_scl);
        probe_emitf("{\"t\":\"note\",\"msg\":\"a device answered on this bus, so "
                    "no panel signal can share those pins - excluding them\","
                    "\"sda\":%d,\"scl\":%d}", bus_sda, bus_scl);
    }

    /* Things only a person can see, and each one accounts for pins that would
     * otherwise look like panel wiring. Cheap to answer, and no instrument
     * here can establish any of them. */
    /* Named-only labels. These explain loading; they never exclude, because a
     * name on a connector does not say which pin is behind it. */
    /* A board carries several of these at once, so ask until there are no
     * more rather than making one of them stand for all of them. */
    static const probe_option_t MARKS[] = {
        {"tf",   "TF / microSD"},
        {"bat",  "BAT / battery"},
        {"spk",  "SPK / speaker"},
        {"uart", "UART1 or a second serial header"},
        {"i2c",  "I2C header"},
        {"gpio", "A GPIO / expansion header"},
        {"done", "That is all of them"},
    };
    int marks = 0;
    bool taken[7] = {false};
    for (int round = 0; round < 6; round++) {
        /* Offer only what has not been picked. Re-listing an answer someone
         * has already given invites them to give it again, which is what
         * happened the first time this ran. */
        probe_option_t left[7];
        int map[7], nleft = 0;
        for (int i = 0; i < 7; i++) {
            if (i != 6 && taken[i]) {
                continue;
            }
            map[nleft] = i;
            left[nleft++] = MARKS[i];
        }
        if (nleft <= 1) {
            break;                          /* only "that is all" remains */
        }
        int pick = probe_ask("board.marks",
                             round == 0 ? "Which of these are printed on the board?"
                                        : "Any others?",
                             PROBE_UI_SELECT, left, nleft, 90000);
        if (pick < 0 || map[pick] == 6) {
            break;
        }
        taken[map[pick]] = true;
        marks++;
        probe_emitf("{\"t\":\"note\",\"msg\":\"%s noted - it accounts for loaded "
                    "pins that are not the panel. Its pins are not identified, "
                    "so nothing is excluded on this alone\"}",
                    MARKS[map[pick]].label);
    }
    if (marks) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d marking(s) noted\"}", marks);
    }

    /*
     * The silkscreen. Two kinds of marking, and only one of them is safe to
     * eliminate on.
     *
     * A label like UART0, I2C, SPK, TF or BAT names a *peripheral*. It says
     * something is there and therefore that some pins are legitimately
     * loaded, but not which - so it adjusts what loading means and nothing
     * more.
     *
     * A number printed next to a header - IO40, IO19 - is different. It is
     * the board telling us that pin is broken out for a user, and a panel's
     * data bus is not broken out to a header. That is a certain match, so it
     * eliminates.
     */
    char line[96];
    if (probe_ask_line("board.headers",
                       "Are GPIO numbers printed next to any headers or pads "
                       "(IO40, IO19...)? Type them separated by spaces, or "
                       "press enter to skip",
                       line, sizeof(line), 120000) == 0) {
        int claimed = 0;
        for (const char *p = line; *p; ) {
            while (*p && (*p < '0' || *p > '9')) {
                p++;                       /* skips the IO / GPIO prefixes too */
            }
            if (!*p) {
                break;
            }
            int v = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10 + (*p++ - '0');
            }
            if (v <= 48 && !probe_pin_is_dangerous(v)) {
                spoken_for |= 1ULL << v;
                claimed_by_header |= 1ULL << v;
                claimed++;
            }
        }
        if (claimed) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d pin(s) are broken out to "
                        "headers, so they are not the panel bus - excluded\"}",
                        claimed);
        }
    }

    /* A finger is an instrument, and the operator is already here. Anything
     * that moves under one is the touch subsystem's, not the panel's. */
    static const probe_option_t TOUCHQ[] = {
        {"yes",  "Yes, it has a touchscreen"},
        {"no",   "No touch, or not sure"},
    };
    if (probe_ask("board.touch", "Does the panel have touch? A finger can rule "
                  "pins out that no measurement can", PROBE_UI_BUTTONS,
                  TOUCHQ, 2, 60000) == 0) {
        uint64_t moved = 0;
        int m = probe_touch_moved(&moved, 4);
        if (m > 0) {
            spoken_for |= moved;
            claimed_by_finger |= moved;
            touch_driven |= moved;
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d pin(s) moved under a finger "
                        "and are excluded from panel candidates\"}", m);
        } else if (m == 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing moved. Either the touch "
                        "INT line is not routed to the MCU - which is true of "
                        "some real boards - or the controller does not assert it "
                        "until its bus is initialised. Not a failure.\"}");
        }
    }

    /* Static, not stack. These are ~1.2 kB between them and this function
     * then calls down into the ask machinery, which needs a kilobyte of its
     * own for one line of JSON. A task stack is the wrong place for either. */
    static const char *state[49];
    static int mv[49];
    static probe_pin_reading_t raw[49];
    int loaded = 0, freep = 0;
    for (int p = 0; p < 49; p++) {
        state[p] = probe_pin_observe_ex(p, &mv[p], &raw[p]);
        if (!strcmp(state[p], "free")) {
            freep++;
        } else if (measured_loaded(state[p])) {
            loaded++;
        }
    }
    /* Every pin, with what it actually measured. The summary above says how
     * many pins are loaded; it does not say which, or how, and both of those
     * are what the selection rules are written against. Two rules for picking
     * backlight candidates were written from what a circuit ought to measure
     * and were wrong on real boards - and the evidence that showed it was a
     * handful of numbers that only reached the log by accident, as part of an
     * unrelated I2C note. This makes that evidence the normal output, so a
     * pasted transcript is enough to test a rule against a real board. */
    for (int p = 0; p < 49; p++) {
        if (!state[p] || probe_pin_is_dangerous(p)) {
            continue;               /* never measured, or never ours to drive */
        }
        /* bl_tier is the field that matters now. bl_ok is kept because two
         * recorded runs are read with it, but it only ever meant "not
         * refused outright", and reading it as "would be searched" is the
         * mistake that lost two boards. */
        pl_bl_tier_t bt = pl_backlight_tier(state[p], mv[p], raw[p].mv_up);
        probe_emitf("{\"t\":\"pin\",\"gpio\":%d,\"state\":\"%s\",\"mv\":%d,"
                    "\"up\":%d,\"dn\":%d,\"mv_up\":%d,\"mv_dn\":%d,"
                    "\"driven\":%s,\"bl_ok\":%s,\"bl_tier\":\"%s\"}",
                    p, state[p], mv[p], raw[p].digital_up, raw[p].digital_dn,
                    raw[p].mv_up, raw[p].mv_dn,
                    raw[p].moved ? "true" : "false",
                    bt != PL_BL_NEVER ? "true" : "false",
                    pl_backlight_tier_name(bt));
    }
    probe_emitf("{\"t\":\"inventory\",\"loaded\":%d,\"free\":%d,\"note\":\"loaded "
                "means something is holding or damping the pin. A panel's inputs "
                "are high-impedance, so this ranks candidates - it does not "
                "decide them.\"}", loaded, freep);

    /* 2 - score. A candidate needing a pin the chip reserves is impossible;
     *     everything else is a matter of degree. */
    static int score[PROBE_CANDIDATE_COUNT];
    /* Kept so the backlight filter can be taken back. It is the only filter
     * here resting on a single answer about a single pin, and when it is
     * wrong it removes everything - including the right board. */
    static int score_before_bl[PROBE_CANDIDATE_COUNT];
    bool bl_filtered = false;
    int n_killed = 0, n_reported = 0;
    unsigned pkgver = 0;
#if CONFIG_IDF_TARGET_ESP32
    pkgver = esp_efuse_get_pkg_ver();
#endif
    const pl_chip_t chipkind = probe_chip_kind();
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        pl_fit_t why = PL_FIT_OK;
        int killed_pin = -1;
        score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                      (pl_bus_t) c->bus, chipkind, pkgver,
                                      state, spoken_for, &why, &killed_pin);
        bool impossible = (score[i] < 0);
        bool killed_by_answer = (why == PL_FIT_TAKEN);
        /* An answer that eliminates a candidate is worth naming. A wrong
         * header number silently removed the only schematic-verified map for
         * this board in one run, and everything downstream failed because of
         * it with nothing pointing back here. */
        if (impossible && killed_by_answer && n_killed < 8) {
            bool by_header = (claimed_by_header >> killed_pin) & 1ULL;
            const char *by = by_header ? "a pin you named as a header"
                           : ((claimed_by_i2c >> killed_pin) & 1ULL)
                             ? "a pin the I2C scan found a device on"
                             : "a pin that moved under your finger";
            probe_emitf("{\"t\":\"ruled_out\",\"id\":\"%s\",\"by\":\"%s\","
                        "\"pin\":%d,\"note\":\"if that pin is actually part of "
                        "this panel's bus, this candidate should not have been "
                        "removed\"}", c->id, by, killed_pin);
            n_killed += by_header ? 1 : 0;
            n_reported++;
        }
    }
    /* 2a - what the board file already settles.
     *
     * A candidate on a different bus, or declaring a different panel, is not a
     * lower-ranked possibility - it is a contradiction of something a person
     * read off a schematic. Removing them here is what makes the invariant
     * downstream simple enough to be worth stating: no verdict can disagree
     * with the file, because nothing that disagrees is ever tried. */
    int matched_ci = -1;
    if (matched) {
        int cut_by_file = 0;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (strcmp(c->id, matched->id) == 0) {
                matched_ci = (int) i;
            }
            if (score[i] < 0) {
                continue;
            }
            if (pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                    (pl_bus_t) matched->bus,
                                    matched->width, matched->height)
                != PL_AGREE_OK) {
                score[i] = -1;
                cut_by_file++;
            }
        }
        if (cut_by_file) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d candidate(s) contradict the "
                        "board file this run matched (%s: %s, %dx%d) and are not "
                        "worth an operator's time - a map on the wrong bus, or "
                        "for a different panel, cannot be this board however "
                        "well its pins happen to score\",\"id\":\"%s\"}",
                        cut_by_file, matched->id,
                        pl_bus_name((pl_bus_t) matched->bus),
                        matched->width, matched->height, matched->id);
        }
        if (matched_ci >= 0 && score[matched_ci] >= 0
            && file_states_pins(matched)) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the board file for %s matched "
                        "this touch bus and states a complete pin map. That is "
                        "not a candidate to rank, it is a fact needing one "
                        "confirmation, so it is tried first whatever it "
                        "scores.\",\"id\":\"%s\"}", matched->id, matched->id);
        }
    }

    /* Only an answer is worth warning about, because only an answer can be
     * taken back. A measurement being wrong is a different problem and this
     * advice does not help with it. */
    if (n_killed) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"%d candidate(s) were ruled out by "
                    "pins you named as headers, not by measurement. If any of "
                    "those names was wrong, re-run and leave it out.\"}",
                    n_killed);
    }
    (void) n_reported;

    /* 2b - the backlight, before any full pin map. One pin, observable
     *      without pixels, and it cuts the field by an order of magnitude.
     *
     * Tiers, not a filter. "Can this pin be a backlight" turned out to be two
     * questions wearing one answer: whether driving it is safe, and whether
     * it is likely. Only the first can exclude, and it does so for very
     * little - an output that moves, a divider, a rail. Everything else is
     * ordered, safest first, and the corpus frequency ranks pins *within* a
     * tier. A halving group is the unit of risk, so a group never mixes
     * tiers: each tier is searched on its own.
     *
     * This is the correction that cost two boards. Both put their backlight
     * on a pin the old rule refused outright - GPIO2 on the 7", GPIO27 on the
     * 2.4" - and on both the panel lit later, when a trial happened to drive
     * the pin the search had thrown away. See the long note in logic.h. */
    static int bl_tier_pins[PL_BL_FREE + 1][MAX_BL];
    int bl_tier_n[PL_BL_FREE + 1] = {0};
    /* Safest first. This array is the search order and the report order. */
    static const pl_bl_tier_t BL_ORDER[] = {
        PL_BL_FREE, PL_BL_PULLED, PL_BL_UNKNOWN, PL_BL_DRIVEN,
    };
    /* Every pin any board has used as a backlight, not only the survivors' -
     * a candidate can be wrong about the bus and right about the backlight,
     * and the backlight has to be found first or nothing after it is
     * visible. */
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "backlight") != 0) {
            continue;
        }
        int p = PROBE_PIN_FREQ[f].pin;
        /* Deliberately NOT filtered by spoken_for. A backlight enable is
         * commonly broken out to a header as well - GPIO21 on the CYD family
         * is exactly that - so excluding header pins here loses the pin that
         * makes everything afterwards visible. The header rule is about the
         * data bus, and a backlight is not the bus. */
        if (probe_pin_is_dangerous(p) || (touch_driven >> p & 1ULL)
            || pl_pin_boot_strap(probe_chip_kind(), p)
            || (bus_sda >= 0 && (p == bus_sda || p == bus_scl))) {
            continue;
        }
        bl_add(bl_tier_pins, bl_tier_n, p, state[p], mv[p], raw[p].mv_up);
    }
    /* Every candidate's backlight, including maps that were ruled out. A map
     * can be wrong about its bus - or eliminated by a mistaken answer - and
     * still be right about which pin lights the panel, and without a lit
     * panel nothing after this can be judged at all. */
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *cc = &PROBE_CANDIDATES[i];
        int p = cc->sig[pl_backlight_slot((pl_bus_t) cc->bus)];
        if (p < 0 || probe_pin_is_dangerous(p) || (touch_driven >> p & 1ULL)
            || pl_pin_boot_strap(probe_chip_kind(), p)) {
            continue;
        }
        /* What must be excluded is a pin something is *driving*, because
         * driving against it is a short rather than a test - and a mid-rail
         * pin, which is a divider and cannot be a backlight control.
         *
         * Everything else gets a turn, in one order or another, and it has to.
         * Requiring a pin to measure "free" is what made this search useless
         * on a real board: 15 of its 20 pins were loaded, the candidate list
         * came out as exactly the 5 free ones, and GPIO4 - the actual
         * backlight, named outright by the map that later lit the panel - was
         * never in it. Then refusing "held_low" did the same thing again, on
         * the 7" board's GPIO2 and the 2.4" board's GPIO27. */
        bl_add(bl_tier_pins, bl_tier_n, p, state[p], mv[p], raw[p].mv_up);
    }

    /* Rank within each tier by how often the corpus has used that pin as a
     * backlight. Across tiers the order is safety, and likelihood does not
     * get to overrule it. */
    int nbl = 0;
    for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
        bl_rank(bl_tier_pins[BL_ORDER[t]], bl_tier_n[BL_ORDER[t]]);
        nbl += bl_tier_n[BL_ORDER[t]];
    }

    /* What the board file already knows.
     *
     * Stage 3 matched this touch bus against the boards on file and said so.
     * If one of them names a backlight pin then this is not a search at all,
     * it is a lookup with one confirming question - and it is also the safest
     * test available, because a person has read the schematic. Running the
     * blind search anyway spends the operator's attention on a fact already
     * in the repository. The 7" board is exactly this case: its file says
     * `backlight: 2`, the run matched that file, and then drove nineteen
     * other pins in both polarities. */
    int bl_hint = -1;
    const char *bl_hint_id = NULL;
    if (matched) {
        int p = matched->sig[pl_backlight_slot((pl_bus_t) matched->bus)];
        if (p >= 0 && p <= 48 && !probe_pin_is_dangerous(p)
            && pl_backlight_tier(state[p], mv[p], raw[p].mv_up) != PL_BL_NEVER) {
            bl_hint = p;
            bl_hint_id = matched->id;
        }
    }

    /* One announcement, in search order, covering every pin any phase may
     * drive. A recorded run is checked against this list, so a pin driven
     * later and not named here is a defect - which is why the last tier
     * belongs in it even though most runs never reach it. */
    if (nbl >= 1) {
        char list[224] = "";
        for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            const int *pp = bl_tier_pins[BL_ORDER[t]];
            for (int i = 0; i < bl_tier_n[BL_ORDER[t]]
                            && strlen(list) < sizeof(list) - 8; i++) {
                char one[8];
                snprintf(one, sizeof(one), "%s%d", list[0] ? "," : "", pp[i]);
                strlcat(list, one, sizeof(list));
            }
        }
        probe_emitf("{\"t\":\"note\",\"msg\":\"backlight candidates, most likely "
                    "first: %s. These are the only pins about to be driven.\"}",
                    list);
        /* And the reasoning, as data. Order alone does not say why a pin is
         * where it is, and the tier is the whole argument. */
        char tiers[224] = "";
        for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            char one[80];
            char pins[56] = "";
            for (int i = 0; i < bl_tier_n[BL_ORDER[t]]
                            && strlen(pins) < sizeof(pins) - 8; i++) {
                char v[8];
                snprintf(v, sizeof(v), "%s%d", i ? "," : "",
                         bl_tier_pins[BL_ORDER[t]][i]);
                strlcat(pins, v, sizeof(pins));
            }
            snprintf(one, sizeof(one), "%s\"%s\":[%s]", t ? "," : "",
                     pl_backlight_tier_name(BL_ORDER[t]), pins);
            strlcat(tiers, one, sizeof(tiers));
        }
        char declared[8] = "";
        if (bl_hint >= 0) {
            snprintf(declared, sizeof(declared), "%d", bl_hint);
        }
        /* Data on one line and prose on another, because both on one exceeds
         * the emit buffer and a truncated line is unparseable. */
        probe_emitf("{\"t\":\"backlight_tiers\",\"declared\":[%s],%s}",
                    declared, tiers);
        probe_emitf("{\"t\":\"note\",\"msg\":\"those tiers are tried in that "
                    "order, and the order is how safe each pin is to drive "
                    "rather than how likely it is to be the answer - likelihood "
                    "only ranks pins within a tier. free follows the internal "
                    "pull-up; pulled lifts partway, which is what a backlight "
                    "behind a pull-down looks like; unknown has no ADC on that "
                    "pin, and absent data is never grounds to exclude; driven "
                    "cannot be lifted at all, and goes %d at a time last.\"}",
                    PL_BL_LAST_RESORT_GROUP);
        if (bl_hint >= 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"the board file for %s matched "
                        "this touch bus and names GPIO %d as its backlight. That "
                        "is not a search, it is a lookup someone read off a "
                        "schematic - so it is confirmed first.\",\"id\":\"%s\","
                        "\"pin\":%d}", bl_hint_id, bl_hint, bl_hint_id, bl_hint);
        }
    }

    /* Remember what a later stage would have to reconsider, if the operator
     * turns out to see a light this pass could not find. The pinned tier is
     * the one the operator may have declined, and the one whose answers are
     * most worth doubting. */
    s_bl_nlast = 0;
    for (int i = 0; i < bl_tier_n[PL_BL_DRIVEN] && s_bl_nlast < MAX_BL; i++) {
        s_bl_last[s_bl_nlast++] = bl_tier_pins[PL_BL_DRIVEN][i];
    }

    int backlight = -1;
    bool rest_lit = false;
    int bl_level = 1;
    if (nbl >= 1 || bl_hint >= 0) {
        probe_emitf("{\"t\":\"stage\",\"name\":\"backlight\",\"doing\":\"finding "
                    "the backlight among %d candidate pins, safest tier first, "
                    "halving within a tier\"}", nbl);

        /* Phase 0 - the lookup. One pin, one question. */
        if (bl_hint >= 0) {
            int one[1] = {bl_hint};
            backlight = find_backlight(one, 1, &rest_lit, &bl_level);
            if (backlight < 0) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"the board file's pin did "
                            "not light anything, so either this is not that "
                            "board or the file is wrong. Searching after "
                            "all.\"}");
            }
        }
        /* Phases 1..4 - one tier at a time, safest first. */
        for (size_t t = 0;
             backlight < 0 && t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
            pl_bl_tier_t tier = BL_ORDER[t];
            int cnt = bl_tier_n[tier];
            if (cnt == 0) {
                continue;
            }
            if (tier == PL_BL_DRIVEN) {
                /* The one tier that is a risk rather than a cost, so it is
                 * the one tier that asks. Reached only when everything safer
                 * has failed, which on both of this project's boards is every
                 * time - and the alternative is not "stay safe", it is
                 * finishing the run blind with every answer taken on a dark
                 * screen. */
                backlight = search_pinned(bl_tier_pins[tier], cnt,
                                          &rest_lit, &bl_level);
                continue;
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"trying the %d pin(s) in the "
                        "'%s' tier\",\"tier\":\"%s\"}", cnt,
                        pl_backlight_tier_name(tier),
                        pl_backlight_tier_name(tier));
            backlight = find_backlight(bl_tier_pins[tier], cnt,
                                       &rest_lit, &bl_level);
        }

        if (backlight < 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate pin lit the panel. "
                        "It may be active-low, driven through an IO expander, or "
                        "simply always on - carrying on without this filter\"}");
            probe_emitf("{\"t\":\"warn\",\"msg\":\"WITHOUT A BACKLIGHT EVERY ANSWER "
                        "AFTER THIS IS UNRELIABLE. A candidate can draw a "
                        "perfect image into a dark panel and look like a "
                        "failure. If you saw a brief flash during any trial, "
                        "that trial was working - answer for what you saw, not "
                        "for what is on the glass now. Every question from here "
                        "on carries an option that says the backlight has just "
                        "come on; choosing it goes back and finds the pin.\"}");
        } else {
            probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,\"active\":\"%s\","
                        "\"rest_state\":\"%s\",\"tier\":\"%s\",\"note\":\"polarity "
                        "was measured, not assumed - %s\"}",
                        backlight, bl_level ? "high" : "low",
                        rest_lit ? "lit" : "dark",
                        pl_backlight_tier_name(
                            pl_backlight_tier(state[backlight], mv[backlight],
                                              raw[backlight].mv_up)),
                        rest_lit ? "the panel was already on, so it was found by "
                                   "turning it off" : "found by turning it on");
            probe_backlight_set_verdict(backlight, bl_level, false);
            int cut = 0;
            memcpy(score_before_bl, score, sizeof(score));
            bl_filtered = true;
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                const probe_candidate_t *bc = &PROBE_CANDIDATES[i];
                int bslot = pl_backlight_slot((pl_bus_t) bc->bus);
                if (score[i] >= 0 && bc->sig[bslot] != backlight) {
                    score[i] = -1;
                    cut++;
                }
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"%d candidates ruled out by the "
                        "backlight alone\"}", cut);
        }
    }

    /* 3 - present the shortlist before driving anything. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"shortlist\",\"doing\":\"ranking %d "
                "candidate pin maps by how well each agrees with the "
                "measurements\"}", (int) PROBE_CANDIDATE_COUNT);
    int order[TRY_LIMIT];
    int n = 0;
rank_again:
    /* The matched board file first, and not because it scores highest.
     *
     * Scoring ranks maps by how well the pins agree with what was measured,
     * which is evidence. A board file is a different kind of thing: somebody
     * read the schematic and wrote it down. On the 7" run the file was in the
     * pool with 154 harvested maps and lost to six of them, which is the
     * ranking working exactly as designed on an input it should never have
     * been given. One trial settles it either way, and if it draws, the run is
     * over in one question instead of six. */
    if (matched_ci >= 0 && score[matched_ci] >= 0 && file_states_pins(matched)) {
        order[n++] = matched_ci;
        const probe_candidate_t *c = &PROBE_CANDIDATES[matched_ci];
        probe_emitf("{\"t\":\"candidate\",\"rank\":1,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                    "\"source\":\"board file\",\"also_known_as\":\"%s\"}",
                    c->id, c->controller, pl_bus_name((pl_bus_t) c->bus),
                    score[matched_ci], c->aliases);
    }
    /* No touch bus matched a file, but the pin inventory agreed with exactly
     * one. Weaker evidence, and it buys exactly one thing: that map is tried
     * before 154 harvested ones. Nothing is cut, nothing is withheld and no
     * refusal rests on it - see probe_match_boards_by_pins(). */
    if (n == 0) {
        const probe_board_t *pf = probe_pin_matched_file();
        if (pf && file_states_pins(pf)) {
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                if (strcmp(PROBE_CANDIDATES[i].id, pf->id) != 0
                    || score[i] < 0) {
                    continue;
                }
                order[n++] = (int) i;
                const probe_candidate_t *c = &PROBE_CANDIDATES[i];
                probe_emitf("{\"t\":\"candidate\",\"rank\":1,\"id\":\"%s\","
                            "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                            "\"source\":\"pin inventory\",\"also_known_as\":\"%s\"}",
                            c->id, c->controller,
                            pl_bus_name((pl_bus_t) c->bus), score[i], c->aliases);
                break;
            }
        }
    }
    for (int slot = n; slot < TRY_LIMIT; slot++) {
        int best = -1;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            bool taken = false;
            for (int j = 0; j < n; j++) {
                taken |= (order[j] == (int) i);
            }
            if (taken || score[i] < 0) {
                continue;
            }
            if (best < 0
                || rank_better(score[i], score[best], &PROBE_CANDIDATES[i],
                               &PROBE_CANDIDATES[best], ref)) {
                best = (int) i;
            }
        }
        if (best < 0) {
            break;
        }
        order[n++] = best;
        const probe_candidate_t *c = &PROBE_CANDIDATES[best];
        probe_emitf("{\"t\":\"candidate\",\"rank\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\",\"score\":%d,"
                    "\"also_known_as\":\"%s\"}",
                    n, c->id, c->controller, pl_bus_name((pl_bus_t) c->bus),
                    score[best], c->aliases);
    }
    /* An empty field is far more likely to mean a filter was wrong than that
     * a board is unknown, and the backlight filter is the one built on a
     * single answer. It emptied the field once on a board that was in the
     * corpus, schematic-verified, and identified on the next run without it.
     * So back it out and rank again before saying anything so final. */
    if (n == 0 && bl_filtered) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"filtering on the backlight left "
                    "nothing at all, which says more about that answer than "
                    "about this board - no real panel is ruled out by every "
                    "map at once. Putting those candidates back and ranking "
                    "without it.\"}");
        memcpy(score, score_before_bl, sizeof(score));
        bl_filtered = false;
        goto rank_again;
    }
    if (n == 0) {
        /* Nothing drivable fits - which used to be reported as "this wiring is
         * not in the corpus". That is only one of the two things it can mean,
         * and the other one is more likely: 28.6% of the reference set is on a
         * bus this build has no driver for at all, so a board that is in the
         * corpus, and correctly described in it, produces exactly this. Score
         * the off-bus maps with the gate lifted and say which it is.
         *
         * This is the sound half of "the candidates indicate a bus we cannot
         * drive". It never has to compare an off-bus map against an on-bus one
         * - the comparison the long note in logic.h shows cannot be made - it
         * only asks what fits when nothing drivable does. */
        int off_best = -1;
        const probe_candidate_t *off = NULL;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (pl_bus_drivable((pl_bus_t) c->bus, chipkind)) {
                continue;
            }
            /* The board file rules these out too. Naming an rgb map as "what
             * fits" on a board whose own file says i80 would be the same
             * mistake in the other direction. */
            if (matched
                && pl_candidate_agrees((pl_bus_t) c->bus, c->width, c->height,
                                       (pl_bus_t) matched->bus, matched->width,
                                       matched->height) != PL_AGREE_OK) {
                continue;
            }
            int sc = pl_score_candidate_any_bus(c->sig, c->data, c->data_width,
                                                (pl_bus_t) c->bus, chipkind,
                                                pkgver, state, spoken_for,
                                                NULL, NULL);
            if (sc > off_best) {
                off_best = sc;
                off = c;
            }
        }
        if (off) {
            probe_emitf("{\"t\":\"refused\",\"id\":\"%s\",\"bus\":\"%s\","
                        "\"msg\":\"no map this build can drive fits, and %s "
                        "does - a %s panel. This board is not unknown; it is out "
                        "of reach, which is a different answer and a different "
                        "thing to fix.\"}",
                        off->id, pl_bus_name((pl_bus_t) off->bus), off->id,
                        pl_bus_name((pl_bus_t) off->bus));
            probe_emitf("{\"t\":\"note\",\"msg\":\"that is a ranking, not a "
                        "measurement of the bus - nothing on these pins can be "
                        "measured to say which bus they are. What is certain is "
                        "that every map this build could drive was ruled out by "
                        "a pin the chip reserves or an answer given here.\"}");
            return false;
        }
        if (matched) {
            /* Two filters could have done this and they mean opposite things.
             * Say which, because "not in the corpus" is a claim about the
             * repository and the operator can check it. */
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing is left, and this run "
                        "matched the board file for %s - so either that match "
                        "is wrong, or the file disagrees with every map that "
                        "would otherwise have been offered\",\"id\":\"%s\"}",
                        matched->id, matched->id);
        }
        probe_emitf("{\"t\":\"note\",\"msg\":\"every candidate needs a pin this chip "
                    "reserves, so none of them can be this board. That is a real "
                    "answer: this wiring is not in the corpus.\"}");
        return false;
    }

    /* 4 - the panel decides. */
    static const probe_option_t GO[] = {
        {"go",   "Try them, in order"},
        {"stop", "Not now"},
    };
    if (probe_ask("discover.go",
                  "Ready to try these pin maps. Each one drives real pins - "
                  "candidates needing a reserved pin were already discarded",
                  PROBE_UI_BUTTONS, GO, 2, 120000) != 0) {
        return false;
    }

    static const probe_option_t SAW[] = {
        {"bars",    "Clean vertical stripes of colour, side by side"},
        {"colours", "Colour or noise, but not clean stripes"},
        {"flash",   "A picture appeared for an instant, then the screen "
                    "went dark again"},
        {"nothing", "Nothing - the screen stayed as it was"},
        {"again",   "Draw it again"},
        {"stop",    "Stop trying"},
        /* The inverse observation, and until now there was no true answer for
         * it. A panel that was lit and has gone dark has not "stayed as it
         * was" and has not flashed a picture, so an operator watching that
         * happen had to choose something untrue - and one did, which put a
         * verdict on a board that had never drawn. It is always offered,
         * because a map can take the lamp away whether or not the lamp is
         * known, and it never produces a verdict. */
        {"dark",    "The screen went DARK - the backlight turned off"},
        /* Offered only while the lamp is unknown, and last so that every
         * index above it is unchanged. The operator is looking at the panel
         * for the whole run; if the search missed the backlight and a trial
         * happens to drive it, they are the instrument that notices. Asking
         * them to hold that observation until the end of the run, or to fold
         * it into "nothing", is how the last two sessions were lost. */
        {"backlight", "The BACKLIGHT just came on - the screen lit up"},
    };
    /* 7 questions, or 8 while there is still a lamp to find. */
    size_t nsaw = s_bl_known ? 7 : 8;
    /* Whether anything is lighting the panel while these maps are judged. If
     * it is not, a "nothing" answer is about the lamp and not about the map. */
    bool lamp_known = (backlight >= 0);
    bool bl_late = false, had_dark_trials = false;
    /* The corpus control-tuple sweep runs at most once a run. */
    bool swept = false;
    /* The best rgb guess this whole run has found, if any - see RGBT_SPENT
     * and PL_RGB_CANDIDATE_BUDGET. Declared before retry_lit so a guess found
     * on an earlier pass survives a later one (the lamp found late, or the
     * tuple sweep) finding nothing real either. First candidate to reach
     * RGBT_SPENT wins it and later ones do not replace it - ranking is
     * itself evidence here, same as everywhere else in this file, so the
     * best-ranked guess is kept over a later one. */
    bool rgb_gaveup_have = false;
    probe_candidate_t rgb_gaveup_fitted;
    const probe_candidate_t *rgb_gaveup_c = NULL;
retry_lit:
    for (int i = 0; i < n; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[order[i]];
        probe_emitf("{\"t\":\"trying\",\"rank\":%d,\"of\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\",\"bus\":\"%s\"}",
                    i + 1, n, c->id, c->controller,
                    pl_bus_name((pl_bus_t) c->bus));
        if (c->bus == BUS_RGB) {
            /* A different bus, a different question, and a different way of
             * being wrong - so a different trial. Folding it into the loop
             * below would mean asking about "clean vertical stripes" on a bus
             * where the informative answers are "it rolls" and "it is shifted",
             * and PROBING.md's rule 2 says what happens then: the honest answer
             * is not on the list, so it gets answered anyway and answered
             * wrongly. */
            if (s_rgb_attempts >= PL_RGB_CANDIDATE_BUDGET) {
                probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"this run's "
                            "rgb discovery budget of %d candidates is already "
                            "spent - not driving this map. A guess already in "
                            "hand is safer than an unbounded number of blind "
                            "~20-pin trials\"}", c->id, PL_RGB_CANDIDATE_BUDGET);
                continue;
            }
            static probe_candidate_t fitted;
            rgb_try_t r = try_rgb(c, state, chipkind, pkgver, spoken_for,
                                  &lamp_known, &bl_late, &fitted);
            if (r != RGBT_REFUSED) {
                s_rgb_attempts++;
            }
            if (r == RGBT_STOP) {
                probe_panel_down();
                return false;
            }
            if (r == RGBT_LAMP) {
                had_dark_trials = true;
                if (bl_late) {
                    nsaw = 7;
                }
                continue;
            }
            if (r == RGBT_DREW || r == RGBT_CLOSE) {
                if (!verdict_agrees(c, matched)) {
                    probe_panel_down();
                    continue;
                }
                return rgb_accept(c, &fitted, r == RGBT_DREW, true);
            }
            if (r == RGBT_SPENT || r == RGBT_UNSTABLE) {
                /* Not accepted here even when it is the best thing this run
                 * has found: esp32_4827s043c - the NAMED match, from the
                 * wiring-identity stage - went untried in the real transcript
                 * this landed against because rank 3 ran its ladder out and
                 * the run accepted that guess on the spot instead of trying
                 * rank 4. rgb_note_gaveup remembers it instead, in case
                 * nothing stronger ever turns up. */
                rgb_note_gaveup(r, c, &fitted, matched, &rgb_gaveup_have,
                                &rgb_gaveup_fitted, &rgb_gaveup_c);
                probe_panel_down();
                continue;
            }
            /* Nothing, or a refusal that named itself. Either way this map has
             * not been judged if there was no lamp to judge it by. */
            had_dark_trials |= !lamp_known;
            probe_panel_down();
            continue;
        }
        if (!probe_panel_up_candidate(c) || !probe_bars()) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not initialise - "
                        "moving on\",\"id\":\"%s\"}", c->id);
            continue;
        }
        int saw;
        do {
            /* Naming the pattern matters: someone who does not know that
             * vertical stripes are the target reads a striped screen as
             * noise, and a correct map gets discarded. */
            saw = probe_ask("discover.saw",
                            "A pattern of vertical colour stripes has just been "
                            "sent to the screen. What do you actually see?",
                            PROBE_UI_BUTTONS, SAW, nsaw, 120000);
            if (saw == 4 && !probe_bars()) {      /* draw it again */
                break;
            }
        } while (saw == 4);
        if (saw == 5 || saw < 0) {
            probe_panel_down();
            return false;
        }
        if (saw == 4) {
            /* "Draw it again" survived the loop above, which means the redraw
             * failed rather than that the operator asked for another. Every
             * test below reads a value that describes the glass, and none of
             * them matches, so this used to fall all the way through to the
             * verdict and report a map that had just stopped drawing as the
             * board. Found while giving the rgb path the same loop; it is the
             * same bug, and it is one line either way. */
            probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the panel "
                        "stopped accepting draws part-way through, so there is "
                        "nothing to describe - not a judgement on this map\"}",
                        c->id);
            probe_panel_down();
            continue;
        }
        if (saw == 6) {
            /* Lit, and now dark: something this trial is driving is the lamp,
             * or is holding the lamp's enable at the wrong level. Either way
             * it is a statement about the lamp and not about whether this map
             * can draw, so no verdict comes out of it - the map comes down,
             * which hands the pin back and normally brings the light with it,
             * and the run goes back to the backlight with this trial's pins as
             * the field to look in. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            probe_emitf("{\"t\":\"note\",\"msg\":\"the panel went dark while %s "
                        "was being driven. That is evidence about the lamp, not "
                        "about this map - a map cannot be judged on a screen it "
                        "has just switched off - so no verdict comes from it. "
                        "Taking the map down, which hands GPIO %d back.\","
                        "\"id\":\"%s\",\"names\":%d}", c->id, bp, c->id, bp);
            probe_panel_down();
            int known_pin = -1, known_level = 1;
            if (probe_backlight_verdict(&known_pin, &known_level)) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"the lamp this run proved "
                            "is GPIO %d, and it is held for every trial from "
                            "here - this map's declared GPIO %d does not "
                            "replace a measurement.\",\"pin\":%d}",
                            known_pin, bp, known_pin);
            } else if (probe_backlight_retry("the screen went dark while a map "
                                             "was being driven, so a pin this "
                                             "trial drove controls the lamp",
                                             bp)) {
                lamp_known = true;
                bl_late = true;
                nsaw = 7;
            }
            /* Judged in the dark either way, so this map has not been judged. */
            had_dark_trials = true;
            continue;
        }
        if (saw == 7) {
            /* The operator saw the lamp come on. That is the observation the
             * search failed to produce, and this trial names the pins that
             * produced it - so go back to the backlight over those, not over
             * the whole field again.
             *
             * The map has to come down first. Driving a pin the panel driver
             * is also driving is two outputs on one pin, which is the one
             * thing §8 of PROBING.md says never to do. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            probe_emitf("{\"t\":\"note\",\"msg\":\"the panel lit while %s was "
                        "being driven. That map names GPIO %d as its backlight, "
                        "and the trial drove %d pins in all - taking the panel "
                        "down and finding which of them it was.\",\"id\":\"%s\","
                        "\"names\":%d}", c->id, bp, s_bl_ntrial, c->id, bp);
            probe_panel_down();
            if (probe_backlight_retry("the operator reported the backlight "
                                      "coming on during a trial", bp)) {
                lamp_known = true;
                bl_late = true;
            }
            /* Used, once. Whether it found the pin or not, the retry is
             * bounded to one per run, so leaving the option on the screen
             * would be offering something that can no longer do anything. */
            nsaw = 7;
            /* Judged or not, this map was judged on a screen whose lamp state
             * changed underneath the question. Draw it again and ask again. */
            if (!probe_panel_up_candidate(c) || !probe_bars()) {
                continue;
            }
            do {
                saw = probe_ask("discover.saw",
                                "The stripes have been drawn again. What is on "
                                "the screen now?",
                                PROBE_UI_BUTTONS, SAW, nsaw, 120000);
                if (saw == 4 && !probe_bars()) {
                    break;
                }
            } while (saw == 4);
            if (saw == 5 || saw < 0) {
                probe_panel_down();
                return false;
            }
        }
        if (saw == 2) {
            bool lit_now = false;
            /* A flash means the map worked and something turned the panel off
             * again - almost always the backlight, which is a different fault
             * from a dead bus and must not be scored as one.
             *
             * And this map names the pin. Saying "that is a backlight problem"
             * and then running the colour, geometry and orientation tests
             * against a dark panel is what happened on a real board: every
             * answer after this point was taken on an unlit screen and the run
             * ended having established nothing. So light it here. */
            int bslot = pl_backlight_slot((pl_bus_t) c->bus);
            int bp = c->sig[bslot];
            /* Only when the run has no lamp of its own.
             *
             * This ladder holds the pin *this map declares*, and that is the
             * right thing to do exactly once: when nothing better is known.
             * Once a pin has been driven and the panel has been seen to light,
             * that pin is the run's lamp, and reaching in here to hold a
             * different one because the next candidate's file says so is how
             * a screen that had just been got working went dark again on the
             * very next trial - with the operator then judging maps on it. A
             * map's guess does not override a measurement. */
            int have_pin = -1, have_level = 1;
            if (probe_backlight_verdict(&have_pin, &have_level)) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"a flash, and this run "
                            "already knows its lamp: GPIO %d, active %s, which "
                            "is held for every trial. This map declares GPIO "
                            "%d and that is not tried - a measurement outranks "
                            "a map's guess.\",\"pin\":%d}",
                            have_pin, have_level ? "high" : "low", bp, have_pin);
            } else if (bp >= 0 && !probe_pin_is_dangerous(bp)) {
                static const probe_option_t STAYS[] = {
                    {"yes",   "Yes - the picture is on the screen and staying"},
                    {"lit",   "The screen is LIT now, but there is no picture "
                              "on it"},
                    {"dark",  "No - the screen is still dark"},
                    {"stop",  "Stop"},
                };
                for (int lvl = 1; lvl >= 0; lvl--) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"this map says its "
                                "backlight is on GPIO %d - holding it %s so the "
                                "rest of the run has something to look at\","
                                "\"pin\":%d,\"level\":%d}",
                                bp, lvl ? "high" : "low", bp, lvl);
                    drive_group(&bp, 1, lvl);
                    if (!probe_bars()) {
                        break;
                    }
                    /* Three observations, not two. "No" used to have to carry
                     * both "the screen is dark" and "the screen is lit but the
                     * picture has gone", which are opposite answers about this
                     * pin: the first says it is not the lamp, the second says
                     * it is. Conflating them lost the pin. */
                    int st = probe_ask("bl.hold",
                                       "The backlight pin this map names is now "
                                       "being held on. What is on the screen?",
                                       PROBE_UI_BUTTONS, STAYS, 4, 120000);
                    if (st == 0 || st == 1) {
                        probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,"
                                    "\"active\":\"%s\",\"note\":\"found from the "
                                    "pin map rather than by search - the search "
                                    "had ruled this pin out%s\"}",
                                    bp, lvl ? "high" : "low",
                                    st == 1 ? ". The lamp is this pin; the "
                                              "picture is not there, which is a "
                                              "separate question and is asked "
                                              "again below" : "");
                        lit_now = true;
                        lamp_known = true;
                        bl_late = true;
                        probe_backlight_set_verdict(bp, lvl, true);
                        nsaw = 7;
                        break;
                    }
                    if (st != 2) {
                        probe_panel_down();
                        return false;
                    }
                }
            }
            /* The previous answer was about a dark screen, so it is not an
             * answer about this map. Ask again now the lamp is on, and let
             * the normal handling below judge what is actually drawn. */
            if (lit_now && probe_bars()) {
                do {
                    saw = probe_ask("discover.saw",
                                    "The backlight is now being held on and the "
                                    "stripes have been drawn again. What is on "
                                    "the screen now?",
                                    PROBE_UI_BUTTONS, SAW, nsaw, 120000);
                    if (saw == 4 && !probe_bars()) {
                        break;
                    }
                } while (saw == 4);
                if (saw == 5 || saw < 0) {
                    probe_panel_down();
                    return false;
                }
            }
            if ((saw == 2 || saw == 3) && verdict_agrees(c, matched)) {
                probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\","
                            "\"controller\":\"%s\",\"exact\":false,\"note\":\"a "
                            "flash means this map drew successfully - the panel "
                            "going dark afterwards is a backlight problem, not "
                            "a bus one\"}", c->id, c->controller);
                return true;
            }
        }
        if (saw == 3) {
            /* "Nothing" on an unlit panel is not a statement about this map.
             * Remember it, so that if the lamp is found later these maps get
             * a second look instead of staying discarded. */
            had_dark_trials |= !lamp_known;
            probe_panel_down();
            continue;
        }
        if (saw == 1) {
            /* Colour without structure, or a blank glow: the bus initialised,
             * so this map is probably right and a setting is wrong. Work
             * through those before discarding a candidate that may be it. */
            probe_rescue_white();
        }
        /* Bars, or colour without structure. Either way pixels are landing,
         * which is the thing 6e24 possibilities were hiding. */
        if (!verdict_agrees(c, matched)) {
            probe_panel_down();
            continue;
        }
        probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\",\"controller\":\"%s\","
                    "\"exact\":%s,\"note\":\"%s\"}",
                    c->id, c->controller, saw == 0 ? "true" : "false",
                    saw == 0 ? "pixels land and the data lines are in the right "
                               "order - this pin map is the board"
                             : "pixels land, so the pin set, WR and DC are right "
                               "and only the data line order is wrong - a "
                               "cosmetic error, not a wiring one");
        if (c->bus == BUS_SPI) {
            probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                        "\"bus\":\"spi\",\"also_known_as\":\"%s\",\"sck\":%d,"
                        "\"mosi\":%d,\"miso\":%d,\"cs\":%d,\"dc\":%d,\"rst\":%d,"
                        "\"backlight\":%d}",
                        c->id, c->controller, c->aliases, c->sig[0], c->sig[1],
                        c->sig[2], c->sig[3], c->sig[4], c->sig[5], c->sig[6]);
        } else {
            probe_emitf("{\"t\":\"boardfile\",\"id\":\"%s\",\"controller\":\"%s\","
                        "\"bus\":\"i80\",\"also_known_as\":\"%s\",\"wr\":%d,\"rd\":%d,"
                        "\"dc\":%d,\"cs\":%d,\"rst\":%d,\"backlight\":%d}",
                        c->id, c->controller, c->aliases, c->sig[0], c->sig[1],
                        c->sig[2], c->sig[3], c->sig[4], c->sig[5]);
        }
        return true;
    }
    /* Out of maps, and nothing appeared - on a panel nothing was lighting.
     *
     * That is the inferred trigger, and it is the one that matters most: the
     * operator answered "nothing" to every trial, which reads as a fact about
     * 154 pin maps and is a fact about the lamp. Going back here is the
     * difference between finishing with "this wiring is not in the corpus" and
     * finishing with a working panel. The retry is bounded to once a run, so
     * this cannot loop. */
    if (!lamp_known && had_dark_trials
        && probe_backlight_retry("every candidate map was judged on a panel "
                                 "with no backlight, and none of them showed "
                                 "anything - which says more about the lamp "
                                 "than about the maps", -1)) {
        lamp_known = true;
        bl_late = true;
    }

    /* If the lamp was only found part-way down the list, every map judged
     * before it was judged on a dark screen - including, on a real board, the
     * three ranked above the one that finally drew. Those answers say nothing
     * about those maps, so they are worth exactly one more pass. */
    if (bl_late && had_dark_trials) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight was only found "
                    "part-way down this list, so every map tried before it was "
                    "judged on a dark screen. Those answers were about the lamp, "
                    "not about the wiring - going back over them once with the "
                    "panel lit.\"}");
        had_dark_trials = false;
        goto retry_lit;
    }

    /* The shortlist is empty and nothing drew. On a die that can clock an rgb
     * panel there is one more bounded question, and it does not need this
     * board to be in the corpus at all: which four pins does it scan on.
     *
     * Once a tuple answers, the maps that carry it are a shortlist built from
     * this board's own behaviour rather than from a loading score - so the
     * list is rebuilt and walked again, and the phase costs nothing the second
     * time because the tuple is already in this run's cache. Once per run:
     * the sweep is what produced the new list, so running it against the list
     * it produced would only ever produce the same one. */
    if (!swept) {
        swept = true;
        int hit = rgb_tuple_sweep(state, chipkind, pkgver, spoken_for);
        if (hit >= 0) {
            const probe_rgb_control_t *r = &PROBE_RGB_CONTROL[hit];
            int m = 0;
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT && m < TRY_LIMIT; i++) {
                const probe_candidate_t *c = &PROBE_CANDIDATES[i];
                if (c->bus != BUS_RGB || c->data_width < 8) {
                    continue;
                }
                if (c->sig[0] != r->de || c->sig[1] != r->vsync
                    || c->sig[2] != r->hsync || c->sig[3] != r->pclk) {
                    continue;
                }
                order[m++] = (int) i;
            }
            if (m > 0) {
                n = m;
                probe_emitf("{\"t\":\"note\",\"maps\":%d,\"msg\":\"%d "
                            "reference maps are wired to the four pins this "
                            "panel just scanned on. They were not in the "
                            "shortlist - nothing measurable ranked them there - "
                            "and they are now the only maps worth trying, on "
                            "evidence from this board rather than from a "
                            "score\"}", m, m);
                goto retry_lit;
            }
            probe_emitf("{\"t\":\"note\",\"msg\":\"and no reference map "
                        "states a complete colour bus on those four pins, so "
                        "the four are the whole finding. They are worth writing "
                        "into a board file: the sixteen that are left are an "
                        "order, which the stripe pattern names in one draw once "
                        "somebody has the set\"}");
        }
    }

    /* The whole rgb discovery process's real stopping condition: every avenue
     * above that could still reach a CONFIRMED picture - the backlight
     * retry, the lit-panel second pass, the tuple sweep - has been tried,
     * and none of them did. A guess that was never confirmed is still worth
     * more than nothing, so it is accepted here rather than discarded - but
     * rgb_accept's `confidence` field says plainly that this is that guess,
     * not a verified board. */
    if (rgb_gaveup_have) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"the rgb discovery "
                    "budget ran out without any candidate reaching a confirmed "
                    "picture - accepting this one's best guess rather than "
                    "trying further\"}", rgb_gaveup_c->id);
        return rgb_accept(rgb_gaveup_c, &rgb_gaveup_fitted, false, false);
    }

    /* Out of candidates is not the end of the road - the best-scoring map may
     * be correct with one setting wrong, and that is a shorter list than
     * another candidate. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate showed anything. The best "
                "map may still be right with a setting wrong, so working "
                "through those before giving up\"}");
    probe_emitf("{\"t\":\"note\",\"msg\":\"and one thing this outcome can mean "
                "that no measurement here would show: %s\"}",
                probe_chip_kind() == PL_CHIP_S3
                  ? "12.4% of the reference set is qspi, mipi-dsi or i2c, and "
                    "no build here drives any of those. A panel on one of them "
                    "looks exactly like every map failing, because that is what "
                    "it is"
                  : "28.6% of the reference set is rgb, qspi, mipi-dsi or i2c. "
                    "This chip has no LCD_CAM peripheral, so the 16.2% that is "
                    "rgb is out of reach here and would have been attempted on "
                    "an S3");
    if (probe_panel_up_candidate(&PROBE_CANDIDATES[order[0]])) {
        return probe_rescue_white();
    }
    return false;
}
/* @req end */
