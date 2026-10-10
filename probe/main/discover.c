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

#define DISCOVER_AMALGAMATION 1
#include "discover_drive.inc"
#include "discover_backlight.inc"
#include "discover_boardfile.inc"
#include "discover_rgb.inc"

/* Safest first. This array is the search order and the report order. */
static const pl_bl_tier_t BL_ORDER[] = {
    PL_BL_FREE, PL_BL_PULLED, PL_BL_UNKNOWN, PL_BL_DRIVEN,
};

/* Every pin worth trying as a backlight, tiered and ranked; returns how
 * many. Split out of probe_discover() so that "there is no lamp on this
 * panel" is one decision at one call site rather than a condition threaded
 * through the collection, the announcement and the search. */
static int bl_collect(int pins[][MAX_BL], int *n, const char **state,
                      const int *mv, const probe_pin_reading_t *raw,
                      uint64_t touch_driven, int bus_sda, int bus_scl)
{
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
        bl_add(pins, n, p, state[p], mv[p], raw[p].mv_up);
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
        bl_add(pins, n, p, state[p], mv[p], raw[p].mv_up);
    }

    /* Rank within each tier by how often the corpus has used that pin as a
     * backlight. Across tiers the order is safety, and likelihood does not
     * get to overrule it. */
    int nbl = 0;
    for (size_t t = 0; t < sizeof(BL_ORDER) / sizeof(BL_ORDER[0]); t++) {
        bl_rank(pins[BL_ORDER[t]], n[BL_ORDER[t]]);
        nbl += n[BL_ORDER[t]];
    }
    return nbl;
}

/* What kind of display is on the desk, asked because nothing here can
 * measure it: e-paper glass and unlit LCD glass read the same. The answer is
 * recorded as a transcript fact whatever it is, including a timeout, so a
 * later reader and probe/test/test_replay.py can both see what was declared
 * and that a person declared it. @req HW-4 */
static pl_panel_class_t ask_panel_class(void)
{
    static const probe_option_t PANELQ[] = {
        {"lcd",    "Backlit LCD - there is a lamp behind the glass"},
        {"epaper", "E-paper / e-ink - no lamp, the image stays without power"},
        {"unsure", "Not sure"},
    };
    int pick = probe_ask("board.panel_class",
                         "What kind of display is attached? Nothing here can "
                         "measure this, and it decides whether there is a "
                         "backlight to look for at all",
                         PROBE_UI_BUTTONS, PANELQ,
                         sizeof(PANELQ) / sizeof(PANELQ[0]), 60000);
    pl_panel_class_t declared = (pick == 0) ? PL_PANEL_LCD
                              : (pick == 1) ? PL_PANEL_EPAPER
                              : PL_PANEL_UNKNOWN;
    probe_emitf("{\"t\":\"panel_class\",\"declared\":\"%s\",\"source\":"
                "\"operator\",\"asked\":\"board.panel_class\"}",
                pl_panel_class_name(declared));
    return declared;
}

/* Drop the maps the declared class rules out, and say how many and why. A
 * no-op when nobody said, which is what a timeout produces. @req HW-4 */
static void cut_by_panel_class(pl_panel_class_t declared, int *score)
{
    int cut = 0;
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        if (score[i] >= 0 && pl_panel_class_excludes(declared,
                                                     (pl_bus_t) c->bus)) {
            score[i] = -1;
            cut++;
        }
    }
    if (cut) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d candidate(s) are on a "
                    "parallel bus no e-paper panel uses, so they cannot be "
                    "what you described and are not worth an operator's time. "
                    "Only that positive fact excludes here - every spi map is "
                    "kept, including the ones that never recorded whether "
                    "they have a BUSY line\",\"class\":\"%s\"}",
                    cut, pl_panel_class_name(declared));
    }
}

/* The package facts every reserved-pin check reads: the efuse package on a
 * classic ESP32, plus native USB's relaxation once UART0 input proves a
 * bridge (PL_PKG_USB_RELAXED) - so scoring frees 19/20 exactly where
 * probe_pin_is_dangerous() does. @req HW-8 */
static unsigned run_pkgver(void)
{
    unsigned v = probe_console_uart0_input_seen() ? PL_PKG_USB_RELAXED : 0;
#if CONFIG_IDF_TARGET_ESP32
    v |= esp_efuse_get_pkg_ver();
#endif
    return v;
}

/* @req HW-8. Pins no map may drive: another chip's output - measured moving
 * under a held pull, a BUSY a board file in contention names, or the touch
 * INT of the file this run matched. held_low at 0 mV is both NM-EPD-420's BUSY
 * and lilygo_t_display_s3's grounded CS (GPIO 6 on each), so the panel-class
 * answer decides which BUSY lines count: all on e-paper, only held ones when
 * unsure, none on LCD. A touch INT counts where it reads held. */
static bool held(const char *st)
{
    return st && (!strcmp(st, "held_low") || !strcmp(st, "held_high"));
}

static bool driven_by_other(const char *st)
{
    return st && (!strcmp(st, "active") || !strcmp(st, "unstable"));
}

static uint64_t file_busy_bit(const probe_board_t *f, const char *const *state,
                              pl_panel_class_t panel_class)
{
    int b = (f && f->bus == BUS_SPI) ? f->sig[7] : -1;
    if (b < 0 || b > 48 || panel_class == PL_PANEL_LCD) {
        return 0;
    }
    return (panel_class == PL_PANEL_EPAPER || held(state[b])) ? 1ULL << b : 0;
}

/* The touch INT a file names: the controller's output, held by its pull. */
static uint64_t touch_int_bit(const probe_board_t *f, const char *const *state)
{
    int t = f ? f->touch[2] : -1;
    return (t >= 0 && t <= 48 && held(state[t])) ? 1ULL << t : 0;
}

static uint64_t never_drive_set(const probe_board_t *matched,
                                const char *const *state,
                                pl_panel_class_t panel_class)
{
    uint64_t by_file = file_busy_bit(matched, state, panel_class), m = 0;
    for (int i = 0; i < probe_pin_matched_count(); i++) {
        by_file |= file_busy_bit(probe_pin_matched_at(i), state, panel_class);
    }
    by_file |= touch_int_bit(matched, state)
             | touch_int_bit(probe_pin_matched_file(), state);
    for (int p = 0; p < 49; p++) {
        m |= driven_by_other(state[p]) ? 1ULL << p : 0;
        if ((m | by_file) >> p & 1ULL) {
            probe_emitf("{\"t\":\"note\",\"pin\":%d,\"msg\":\"GPIO %d is "
                        "another chip's output (%s), so no map and no backlight "
                        "test drives it this run\"}", p, p,
                        (by_file >> p & 1ULL)
                          ? "a board file this run could be names it BUSY or touch INT"
                          : "measured being driven");
        }
    }
    probe_panel_never_drive(m | by_file);
    return m | by_file;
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
        /* Fires only on exact evidence - a board file this run matched -
         * never on a score comparison, and names the real reason this die
         * cannot reach the bus (e.g. no LCD_CAM for RGB on a classic ESP32),
         * not a generic "unsupported bus" claim. */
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
    /* Separate from the disclaimer above because it isn't true of the RGB
     * path: the backlight search drives at the weakest setting, but an RGB
     * trial hands ~20 pins to LCD_CAM at the default drive and a clock -
     * the RGB path asks for its own consent rather than inherit this note. */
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

    /* And the panel itself, which is the other thing only a person can see.
     * Asked here, beside board.touch, because it is the same kind of
     * question and because everything it changes comes after it. */
    pl_panel_class_t panel_class = ask_panel_class();
    probe_backlight_set_lampless(panel_class == PL_PANEL_EPAPER);

    /* Static, not stack: ~1.2 kB, and the ask machinery below needs a
     * kilobyte of task stack of its own for one line of JSON. */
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
    touch_driven |= never_drive_set(matched, state, panel_class);

    /* And the same pins timed rather than classified, paired with the word
     * above. Collected only: nothing downstream reads a decay record, no
     * score moves on it and no question is asked about it, so it cannot
     * change what this run concludes. It is here because the inventory's
     * loaded/free bit is where sparse maps fail (DETECTION-STRATEGY.md S6),
     * and whether a graded quantity does better than that bit is a question
     * real transcripts answer and this file cannot. @req HW-12 */
    probe_decay_opts_t decay = {.only_gpio = -1};
    probe_pins_decay_sweep(state, &decay);

    /* 2 - score. A candidate needing a pin the chip reserves is impossible;
     *     everything else is a matter of degree. */
    static int score[PROBE_CANDIDATE_COUNT];
    /* Kept so the backlight filter can be taken back. It is the only filter
     * here resting on a single answer about a single pin, and when it is
     * wrong it removes everything - including the right board. */
    static int score_before_bl[PROBE_CANDIDATE_COUNT];
    bool bl_filtered = false;
    int n_killed = 0, n_reported = 0;
    const unsigned pkgver = run_pkgver();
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
    cut_by_panel_class(panel_class, score);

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
    /* An e-paper panel has no lamp, so the whole of this phase - the
     * candidates, the announcement and the halving search - has nothing to
     * find, and driving pins for it is cost and risk against a fact the run
     * already holds. Said in the transcript rather than done silently. */
    int nbl = 0;
    if (panel_class == PL_PANEL_EPAPER) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"you said this is an e-paper "
                    "panel, so there is no backlight to find and the search "
                    "is skipped - no pin is driven looking for a lamp this "
                    "glass does not have, and nothing below asks whether the "
                    "screen is glowing\"}");
        /* Said here rather than left to be inferred from a run that ends
         * without a verdict: skipping a search that could not have worked is
         * not the same as being able to bring this panel up. @req HW-4 */
        probe_emitf("{\"t\":\"note\",\"msg\":\"this run will still probably "
                    "not identify an e-paper board. An EPD panel is "
                    "write-only, holds its last image and takes seconds to "
                    "redraw, and none of the bring-up below accounts for that "
                    "yet - that is HW-23, and it is not done.\"}");
    } else {
        nbl = bl_collect(bl_tier_pins, bl_tier_n, state, mv, raw,
                         touch_driven, bus_sda, bus_scl);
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
    if (matched && panel_class != PL_PANEL_EPAPER) {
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
    /* No touch bus matched a file, but the pin inventory may have - weaker
     * evidence, worth one trial per file before 154 harvested ones, nothing
     * cut or withheld. See promote_pin_matched() and
     * probe_match_boards_by_pins(). */
    n = promote_pin_matched(score, n, order);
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
    size_t nsaw = probe_backlight_settled() ? 7 : 8;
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
            if (rgb_skip_candidate(c)) {
                continue;
            }
            static probe_candidate_t fitted;
            rgb_try_t r = try_rgb(c, state, chipkind, pkgver,
                                  rgb_taken(spoken_for),   /* @req HW-8 */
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
                if (!verdict_agrees((c = rgb_named(c)), matched)) {   /* renamed by a colour fix */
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
            /* Nothing below this point runs once the lamp question is
             * settled: with a verdict the branch above holds the pin
             * that was measured, and on a lampless panel there is no
             * pin to hold and no lit screen to ask about. @req HW-4 */
            } else if (!probe_backlight_settled()
                       && bp >= 0 && !probe_pin_is_dangerous(bp)) {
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
                        "\"backlight\":%d,\"busy\":%d}",
                        c->id, c->controller, c->aliases, c->sig[0], c->sig[1],
                        c->sig[2], c->sig[3], c->sig[4], c->sig[5], c->sig[6],
                        c->sig[7]);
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
