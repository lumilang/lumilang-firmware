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

#include "board_profiles.h"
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
    announce("backlight test", pins, n, level);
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

/* Announce what is about to be driven, as data rather than prose, so a
 * viewer can show it and a log can be read back. */
static void announce(const char *what, const int *pins, int n, int level)
{
    char list[96] = "";
    for (int i = 0; i < n && strlen(list) < sizeof(list) - 8; i++) {
        char one[8];
        snprintf(one, sizeof(one), "%s%d", i ? "," : "", pins[i]);
        strlcat(list, one, sizeof(list));
    }
    probe_emitf("{\"t\":\"driving\",\"pins\":[%s],\"level\":%d,\"why\":\"%s\"}",
                list, level, what);
}

static void drive_group(const int *pins, int n, int level)
{
    if (n > DRIVE_MAX) {
        n = DRIVE_MAX;                      /* never exceed the cap */
    }
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])) {
            continue;
        }
        gpio_set_level(pins[i], level);          /* latch before enabling */
        gpio_config_t out = {.pin_bit_mask = 1ULL << pins[i],
                             .mode = GPIO_MODE_OUTPUT};
        gpio_config(&out);
        /* Weakest drive while exploring. If a measurement was wrong and this
         * pin is driven by something else, ~5 mA of contention is survivable
         * where the 40 mA default may not be. It is still enough to switch a
         * MOSFET gate or an enable line, which is all a backlight needs. */
        gpio_set_drive_capability(pins[i], GPIO_DRIVE_CAP_0);
        gpio_set_level(pins[i], level);
    }
}

static void release_group(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        if (pins[i] < 0 || probe_pin_is_dangerous(pins[i])) {
            continue;
        }
        gpio_config_t in = {.pin_bit_mask = 1ULL << pins[i],
                            .mode = GPIO_MODE_INPUT};
        gpio_config(&in);
    }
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
        {"lit",  "It is lit"},
        {"dark", "It is dark"},
        {"tell", "I cannot tell"},
        {"stop", "Stop"},
    };
    int base = probe_ask("bl.baseline",
                         "Before anything is driven - is the panel lit or dark?",
                         PROBE_UI_BUTTONS, LIT, 3, 120000);
    if (base < 0 || base >= 2) {
        return -1;                          /* cannot tell, or stopped */
    }
    *rest_lit = (base == 0);

    /* Positive, negative, no-change - three outcomes, not two. Merging the
     * last two loses a real distinction: a group that leaves the panel
     * steadily lit contains the pin and something is holding it on, which is
     * a different fact from a group that changes nothing at all. */
    static const probe_option_t CHANGED[] = {
        {"blink", "Yes - it is blinking now"},
        {"was",   "It blinked, but it is dark now"},
        {"on",    "No - it went steadily ON and stayed on"},
        {"none",  "No change at all"},
        {"again", "Show me again"},
        {"stop",  "Stop"},
    };
    const char *q = "Is the panel blinking?";

    /* Polarity, in chunks no larger than the current cap. Chunking is forced
     * by the cap rather than chosen, but it costs nothing: a chunk that
     * responds has also localised the pin to that chunk, which is the first
     * step of the search done for free. */
    int level = -1, found_lo = 0, found_hi = n;
    for (int try_level = 1; try_level >= 0 && level < 0; try_level--) {
        for (int base = 0; base < n && level < 0; base += DRIVE_MAX) {
            int len = (n - base > DRIVE_MAX) ? DRIVE_MAX : n - base;
            for (;;) {
                blink_start(&pins[base], len, try_level);
                int a = probe_ask("bl.polarity", q, PROBE_UI_BUTTONS, CHANGED, 6, 120000);
                blink_stop();
                if (a == 4) {
                    continue;               /* show it again, same group */
                }
                if (a == 5 || a < 0) {
                    return -1;
                }
                if (a <= 2) {               /* blinking, blinked, or steady on */
                    found_lo = base;
                    found_hi = base + len;
                /* Steady-on still means these pins control it - the release
                 * is being overridden by a pull-up, which is a fact worth
                 * keeping rather than a reason to look elsewhere. */
                if (a == 2) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"steady on rather than "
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
    probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight responds to being driven "
                "%s, so it is active %s. Narrowing to which pin.\"}",
                level ? "high" : "low", level ? "high" : "low");

    /* Start from the chunk that answered, not from the whole set. */
    int lo = found_lo, hi = found_hi;
    while (hi - lo > 1) {
        int mid = lo + (hi - lo) / 2;
        int a;
        do {
            blink_start(&pins[lo], mid - lo, level);
            a = probe_ask("bl.glow", q, PROBE_UI_BUTTONS, CHANGED, 6, 120000);
            blink_stop();
        } while (a == 4);                   /* "show me again" */
        if (a == 5 || a < 0) {
            return -1;
        }
        /* Blinking, having blinked, or steady on all mean the pin is here. */
        if (a <= 2) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    if (hi - lo != 1) {
        return -1;
    }
    int a;
    do {
        blink_start(&pins[lo], 1, level);
        a = probe_ask("bl.confirm", q, PROBE_UI_BUTTONS, CHANGED, 6, 120000);
        blink_stop();
    } while (a == 4);
    if (a > 2) {
        return -1;
    }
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

bool probe_discover(void)
{
    if (PROBE_CANDIDATE_COUNT == 0) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"no candidate pin maps compiled in\"}");
        return false;
    }
    probe_panel_down();

    probe_emitf("{\"t\":\"disclaimer\",\"msg\":\"This drives GPIO pins on hardware "
                "it has not identified. It refuses pins the chip reserves and "
                "pins measurement says something else is driving, drives at the "
                "weakest strength, and asks before the first one - but it is "
                "still a guess made with a soldering-iron-free hand on someone "
                "else's board design. Do not run it on hardware you cannot "
                "afford to lose.\"}");

    /* 1 - measure every pin once, so 152 candidates cost one sweep. */
    probe_emitf("{\"t\":\"stage\",\"name\":\"inventory\",\"doing\":\"measuring every "
                "usable pin once, so the whole corpus can be scored against it\"}");
    /* Pins already accounted for by something we have positively identified.
     * A live I2C device on a pin is proof no panel signal shares it - the
     * strongest elimination available, and it costs nothing because the scan
     * already ran. */
    uint64_t spoken_for = 0;
    /* Pins a touch controller drives. Kept apart from spoken_for because the
     * backlight search deliberately ignores that - a backlight enable is
     * often on a header - but must not ignore this: a touch INT line is an
     * output, usually idle high through a pull-up, which is exactly the
     * signature the search accepts. Driving it fights a real driver. */
    uint64_t touch_driven = 0;
    int bus_sda = -1, bus_scl = -1;
    if (probe_last_i2c_bus(&bus_sda, &bus_scl)) {
        spoken_for |= (1ULL << bus_sda) | (1ULL << bus_scl);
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
    int loaded = 0, freep = 0;
    for (int p = 0; p < 49; p++) {
        state[p] = probe_pin_observe(p, &mv[p]);
        if (!strcmp(state[p], "free")) {
            freep++;
        } else if (measured_loaded(state[p])) {
            loaded++;
        }
    }
    probe_emitf("{\"t\":\"inventory\",\"loaded\":%d,\"free\":%d,\"note\":\"loaded "
                "means something is holding or damping the pin. A panel's inputs "
                "are high-impedance, so this ranks candidates - it does not "
                "decide them.\"}", loaded, freep);

    /* 2 - score. A candidate needing a pin the chip reserves is impossible;
     *     everything else is a matter of degree. */
    static int score[PROBE_CANDIDATE_COUNT];
    int n_killed = 0;
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        int s = 0;
        bool impossible = false, killed_by_answer = false;
        int killed_pin = -1;
        /* A map whose signals are all the same pin is not a map. Several
         * corpus entries are placeholders whose pins never got filled in,
         * and trying one wastes the operator's only scarce resource. */
        int distinct = 0;
        for (int k = 0; k < 7; k++) {
            bool dup = false;
            for (int j = 0; j < k; j++) {
                dup |= (c->sig[j] == c->sig[k]);
            }
            if (c->sig[k] >= 0 && !dup) {
                distinct++;
            }
        }
        if (distinct < 3) {
            score[i] = -1;
            continue;
        }
        for (int k = 0; k < 7 && !impossible; k++) {
            int pin = c->sig[k];
            if (pin < 0 || pin > 48) {
                continue;
            }
            if (probe_pin_is_dangerous(pin)) {
                impossible = true;
            } else if (spoken_for >> pin & 1ULL) {
                impossible = true;
                killed_by_answer = true;
                killed_pin = pin;
            } else if (measured_loaded(state[pin])) {
                s += 2;
            }
        }
        for (int k = 0; k < c->data_width && !impossible; k++) {
            int pin = c->data[k];
            if (pin < 0 || pin > 48) {
                continue;
            }
            if (probe_pin_is_dangerous(pin)) {
                impossible = true;
            } else if (spoken_for >> pin & 1ULL) {
                impossible = true;
                killed_by_answer = true;
                killed_pin = pin;
            } else if (!strcmp(state[pin], "held_low")) {
                /* A data line has to swing. One tied hard to ground cannot be
                 * one - unlike CS or RST, which are legitimately strapped low
                 * and are checked in the loop above without this rule. */
                impossible = true;
            } else if (measured_loaded(state[pin])) {
                s += 1;
            }
        }
        /* Only buses this build can actually drive are worth offering. RGB
         * still is not one - it needs a framebuffer this chip may not have. */
        if (c->bus != BUS_I80 && c->bus != BUS_SPI) {
            impossible = true;
        }
        score[i] = impossible ? -1 : s;
        /* An answer that eliminates a candidate is worth naming. A wrong
         * header number silently removed the only schematic-verified map for
         * this board in one run, and everything downstream failed because of
         * it with nothing pointing back here. */
        if (impossible && killed_by_answer && n_killed < 8) {
            probe_emitf("{\"t\":\"ruled_out\",\"id\":\"%s\",\"by\":\"a pin you "
                        "named as a header\",\"pin\":%d,\"note\":\"if that pin is "
                        "actually part of this panel's bus, the answer was "
                        "wrong and this candidate should not have been "
                        "removed\"}", c->id, killed_pin);
            n_killed++;
        }
    }
    if (n_killed) {
        probe_emitf("{\"t\":\"warn\",\"msg\":\"%d candidate(s) were ruled out by "
                    "pins you named as headers, not by measurement. If any of "
                    "those names was wrong, re-run and leave it out.\"}",
                    n_killed);
    }

    /* 2b - the backlight, before any full pin map. One pin, observable
     *      without pixels, and it cuts the field by an order of magnitude. */
    int bl_pins[MAX_BL], nbl = 0;
    /* Every pin any board has used as a backlight, not only the survivors' -
     * a candidate can be wrong about the bus and right about the backlight,
     * and the backlight has to be found first or nothing after it is
     * visible. */
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && nbl < MAX_BL; f++) {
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
            || (bus_sda >= 0 && (p == bus_sda || p == bus_scl))) {
            continue;
        }
        bool ok = !strcmp(state[p], "free");
        if (!ok && !strcmp(state[p], "held_high")) {
            ok = (mv[p] > 0 && mv[p] < 2900);
        }
        bool dup = false;
        for (int k = 0; k < nbl; k++) {
            dup |= (bl_pins[k] == p);
        }
        if (ok && !dup) {
            bl_pins[nbl++] = p;
        }
    }
    /* Every candidate's backlight, including maps that were ruled out. A map
     * can be wrong about its bus - or eliminated by a mistaken answer - and
     * still be right about which pin lights the panel, and without a lit
     * panel nothing after this can be judged at all. */
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT && nbl < MAX_BL; i++) {
        const probe_candidate_t *cc = &PROBE_CANDIDATES[i];
        int p = cc->sig[cc->bus == BUS_SPI ? 6 : 5];   /* slot differs by bus */
        if (p < 0 || probe_pin_is_dangerous(p) || (touch_driven >> p & 1ULL)) {
            continue;
        }
        /* A backlight pin is very often pulled up - that is exactly why a
         * panel can be lit before anything drives it - so requiring "free"
         * here would filter out the most interesting case. What must be
         * excluded is a pin something is *driving*, because driving against
         * it is a short rather than a test.
         *
         * The two look the same digitally and differ under measurement: a
         * pull-up droops when we pull down, a driven output does not. And a
         * mid-rail pin is a divider, which cannot be a backlight control. */
        bool ok = !strcmp(state[p], "free");
        if (!ok && !strcmp(state[p], "held_high")) {
            ok = (mv[p] > 0 && mv[p] < 2900);    /* droops => a resistor */
        }
        if (!ok) {
            continue;
        }
        bool dup = false;
        for (int k = 0; k < nbl; k++) {
            dup |= (bl_pins[k] == p);
        }
        if (!dup) {
            bl_pins[nbl++] = p;
        }
    }

    /* Order by how often each pin has actually been a backlight across the
     * corpus. Binary search does not need it, but the list is reported before
     * anything is driven, and "these are the likely ones" is a more useful
     * thing to show someone than corpus file order. */
    for (int i = 1; i < nbl; i++) {
        int v = bl_pins[i], rank_v = 99;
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
                    && PROBE_PIN_FREQ[f].pin == bl_pins[j]) {
                    rank_j = (int) f;
                    break;
                }
            }
            if (rank_j <= rank_v) {
                break;
            }
            bl_pins[j + 1] = bl_pins[j];
            j--;
        }
        bl_pins[j + 1] = v;
    }

    int backlight = -1;
    if (nbl >= 1) {
        /* Say which pins are about to be driven, before driving them. */
        char list[128] = "";
        for (int i = 0; i < nbl && strlen(list) < sizeof(list) - 8; i++) {
            char one[8];
            snprintf(one, sizeof(one), "%s%d", i ? "," : "", bl_pins[i]);
            strlcat(list, one, sizeof(list));
        }
        probe_emitf("{\"t\":\"note\",\"msg\":\"backlight candidates, most likely "
                    "first: %s. These are the only pins about to be driven.\"}",
                    list);
    }
    if (nbl >= 1) {
        int halving = (int) (32 - __builtin_clz(nbl)) + 1;
        probe_emitf("{\"t\":\"stage\",\"name\":\"backlight\",\"doing\":\"finding "
                    "the backlight among %d candidate pins%s\"}", nbl,
                    halving < nbl ? " by halving, which is fewer questions "
                                    "than trying them one at a time"
                                  : "");
        bool rest_lit = false;
        int bl_level = 1;
        backlight = find_backlight(bl_pins, nbl, &rest_lit, &bl_level);
        if (backlight < 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate pin lit the panel. "
                        "It may be active-low, driven through an IO expander, or "
                        "simply always on - carrying on without this filter\"}");
            probe_emitf("{\"t\":\"warn\",\"msg\":\"WITHOUT A BACKLIGHT EVERY ANSWER "
                        "AFTER THIS IS UNRELIABLE. A candidate can draw a "
                        "perfect image into a dark panel and look like a "
                        "failure. If you saw a brief flash during any trial, "
                        "that trial was working - answer for what you saw, not "
                        "for what is on the glass now.\"}");
        } else {
            probe_emitf("{\"t\":\"verdict\",\"backlight\":%d,\"active\":\"%s\","
                        "\"rest_state\":\"%s\",\"note\":\"polarity was measured, "
                        "not assumed - %s\"}",
                        backlight, bl_level ? "high" : "low",
                        rest_lit ? "lit" : "dark",
                        rest_lit ? "the panel was already on, so it was found by "
                                   "turning it off" : "found by turning it on");
            int cut = 0;
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                if (score[i] >= 0 && PROBE_CANDIDATES[i].sig[5] != backlight) {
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
    for (int slot = 0; slot < TRY_LIMIT; slot++) {
        int best = -1;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            bool taken = false;
            for (int j = 0; j < n; j++) {
                taken |= (order[j] == (int) i);
            }
            if (!taken && score[i] >= 0 && (best < 0 || score[i] > score[best])) {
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
                    n, c->id, c->controller,
                    c->bus == BUS_SPI ? "spi" : "i80", score[best], c->aliases);
    }
    if (n == 0) {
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
        {"bars",    "Coloured bars"},
        {"colours", "Colours, but not bars"},
        {"flash",   "It flashed, then went dark"},
        {"nothing", "Nothing at all"},
        {"again",   "Draw it again"},
        {"stop",    "Stop trying"},
    };
    for (int i = 0; i < n; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[order[i]];
        probe_emitf("{\"t\":\"trying\",\"rank\":%d,\"of\":%d,\"id\":\"%s\","
                    "\"controller\":\"%s\"}", i + 1, n, c->id, c->controller);
        if (!probe_panel_up_candidate(c) || !probe_bars()) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"this map would not initialise - "
                        "moving on\",\"id\":\"%s\"}", c->id);
            continue;
        }
        int saw;
        do {
            saw = probe_ask("discover.saw", "Anything on the panel?",
                            PROBE_UI_BUTTONS, SAW, 6, 120000);
            if (saw == 4 && !probe_bars()) {      /* draw it again */
                break;
            }
        } while (saw == 4);
        if (saw == 5 || saw < 0) {
            probe_panel_down();
            return false;
        }
        if (saw == 2) {
            /* A flash means the map worked and something turned the panel off
             * again - almost always the backlight, which is a different fault
             * from a dead bus and must not be scored as one. */
            probe_emitf("{\"t\":\"verdict\",\"found\":\"%s\",\"controller\":\"%s\","
                        "\"exact\":false,\"note\":\"a flash means this map drew "
                        "successfully - the panel going dark afterwards is a "
                        "backlight problem, not a bus one\"}",
                        c->id, c->controller);
            return true;
        }
        if (saw == 3) {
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
    /* Out of candidates is not the end of the road - the best-scoring map may
     * be correct with one setting wrong, and that is a shorter list than
     * another candidate. */
    probe_emitf("{\"t\":\"note\",\"msg\":\"no candidate showed anything. The best "
                "map may still be right with a setting wrong, so working "
                "through those before giving up\"}");
    if (probe_panel_up_candidate(&PROBE_CANDIDATES[order[0]])) {
        return probe_rescue_white();
    }
    return false;
}
/* @req end */
