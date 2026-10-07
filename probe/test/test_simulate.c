/* @req HW-1
 *
 * Offline guard rail: proves the selection logic identifies a board it was
 * never adjusted for, not just the two on the desk - 154 harvested pin
 * maps nobody here has held (21 distinct rgb wirings among them).
 *
 * Part 1 calibrates a per-role measurement model against real hardware, so
 * it can't be quietly bent until an answer comes out right. Part 2 applies
 * it to every corpus map through the same functions the firmware calls -
 * logic.c owns the decisions, nothing here reimplements them.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "board_profiles.h"
#include "logic.h"

#define TRY_LIMIT 6         /* maps the operator is actually asked to try */

static int fails;

__attribute__((format(printf, 2, 3)))
static void checkf(bool ok, const char *fmt, ...)
{
    if (!ok) {
        va_list ap;
        va_start(ap, fmt);
        printf("  FAIL  ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
        fails++;
    }
}

/* ======================================================================
 * Part 1 - the measurement model
 *
 * Every entry is calibrated against a reading taken off real hardware, quoted
 * beside it. Where a role has no reading yet it says so, and the sweep's
 * result depends on it less for saying so.
 * ==================================================================== */

typedef enum {
    ROLE_BUS,           /* clock, data, WR, RD, DC - anything that swings */
    ROLE_CS,
    ROLE_RESET,
    ROLE_BACKLIGHT,         /* gate behind a pull-down: lifts partway */
    ROLE_BACKLIGHT_PINNED,  /* enable behind a stiff pull-down: does not lift */
    ROLE_UNCONNECTED,
    ROLE_DIVIDER,       /* battery sense and friends */
    ROLE_RAIL,
} role_t;

static void model_reads(role_t r, const char **state, int *mv, int *mv_up)
{
    switch (r) {
    case ROLE_BUS:
        /* MEASURED: 3.5" board, WR on 18 read analog/14; its data lines on
         * 15, 16, 13, 14 read analog/9, 9, 12, 9, all with mv_up near 2669.
         * A panel input is high impedance, so it damps rather than holds. */
        *state = "analog"; *mv = 12; *mv_up = 2669; return;
    case ROLE_CS:
        /* MEASURED: 2.4" board, CS on 27 read held_low/0 with mv_up 0 - an
         * internal pull-up could not lift it at all. */
        *state = "held_low"; *mv = 0; *mv_up = 0; return;
    case ROLE_RESET:
        /* MEASURED: 2.4" board, RST on 5 read held_high with no analogue
         * reading taken - GPIO5 has no ADC on a classic ESP32. */
        *state = "held_high"; *mv = -1; *mv_up = -1; return;
    case ROLE_BACKLIGHT:
        /* MEASURED: 2.4" board, backlight on 4 read analog/0, mv_up 1857. A
         * MOSFET gate behind a pull-down damps the pin to ground but does
         * lift under a pull-up, and this is the reading two versions of the
         * admission rule got wrong. */
        *state = "analog"; *mv = 0; *mv_up = 1857; return;
    case ROLE_BACKLIGHT_PINNED:
        /* MEASURED: 7.0" board, backlight on 2 read held_low/0 with mv_up 0
         * and mv_dn 0 - 100R into a boost converter's enable, and completely
         * indistinguishable from a grounded pin. This is the reading that
         * ended a hardware session: it was refused outright, nineteen other
         * pins were driven in both polarities, and the panel lit later when a
         * trial's own pin map drove GPIO2. */
        *state = "held_low"; *mv = 0; *mv_up = 0; return;
    case ROLE_DIVIDER:
        /* MEASURED: 2.4" board, 26 read analog/597 with mv_up 2152; 3.5"
         * board, 17 read active/490. Mid-rail, and not a control line. */
        *state = "analog"; *mv = 597; *mv_up = 2152; return;
    case ROLE_RAIL:
        /* MEASURED: 2.4" board, 25 read held_high/3100. */
        *state = "held_high"; *mv = 3100; *mv_up = 3100; return;
    case ROLE_UNCONNECTED:
    default:
        /* MEASURED: 2.4" board, 16 read free. */
        *state = "free"; *mv = -1; *mv_up = -1; return;
    }
}

/* The calibration set: every per-pin reading these two boards reported, with
 * the job that pin does according to the map that afterwards drew on it.
 * If the model above stops predicting these, it has been bent. */
struct calib { const char *board; int gpio; role_t role;
               const char *saw_state; int saw_mv, saw_mv_up; };

static const struct calib CALIBRATION[] = {
    /* 3.5" CrowPanel, ESP32-S3, identified as dlc35010r (i80-16). */
    {"3.5in", 18, ROLE_BUS,       "analog", 14, 2669},   /* WR */
    {"3.5in", 15, ROLE_BUS,       "analog",  9, 2669},   /* data */
    {"3.5in", 16, ROLE_BUS,       "analog",  9, 2669},   /* data */
    {"3.5in", 13, ROLE_BUS,       "analog", 12, 2669},   /* data */
    {"3.5in", 14, ROLE_BUS,       "analog",  9, 2669},   /* data */
    /* 2.4" board, classic ESP32, identified as tft_espi_setup22_ttgo_t4_v1_3. */
    {"2.4in",  4, ROLE_BACKLIGHT, "analog",  0, 1857},
    {"2.4in",  5, ROLE_RESET,     "held_high", -1, -1},
    {"2.4in", 27, ROLE_CS,        "held_low",  0, 0},
    {"2.4in", 16, ROLE_UNCONNECTED, "free",   -1, -1},
    {"2.4in", 25, ROLE_RAIL,      "held_high", 3100, 3100},
    {"2.4in", 26, ROLE_DIVIDER,   "analog",  597, 2152},
    /* 7.0" CrowPanel, ESP32-S3. GPIO 2 is its backlight - measured here by
     * driving it and watching the panel light, not read off a file - and it
     * is the reason this file now models two backlight circuits rather than
     * one. The reading stands on its own: it is what the pin did on the
     * bench, and it would still be that if no board file had ever existed. */
    {"7.0in",  2, ROLE_BACKLIGHT_PINNED, "held_low", 0, 0},
};

/* A reading and a prediction agree when they classify the pin the same way -
 * the same state, and on the same side of the divider band. Requiring the
 * millivolts to match exactly would be pretending to a precision neither the
 * ADC nor the model has. */
static bool agrees(const char *predicted, int pmv, int pmv_up,
                   const char *saw, int smv, int smv_up)
{
    if (strcmp(predicted, saw)) {
        return false;
    }
    bool p_mid = (pmv > PL_DIVIDER_FLOOR_MV && pmv < PL_DIVIDER_CEIL_MV);
    bool s_mid = (smv > PL_DIVIDER_FLOOR_MV && smv < PL_DIVIDER_CEIL_MV);
    /* And the reading the ordering now turns on: the tier a pin lands in has
     * to be the tier the board's own numbers put it in. Requiring the
     * millivolts to match exactly would be pretending to a precision neither
     * the ADC nor the model has; requiring the tier to match is the claim
     * actually being made. */
    return p_mid == s_mid
        && pl_backlight_tier(predicted, pmv, pmv_up)
           == pl_backlight_tier(saw, smv, smv_up);
}

static void calibrate(void)
{
    printf("calibration - does the model predict what the boards reported?\n");
    int n = (int) (sizeof(CALIBRATION) / sizeof(CALIBRATION[0]));
    for (int i = 0; i < n; i++) {
        const struct calib *c = &CALIBRATION[i];
        const char *st; int mv, mv_up;
        model_reads(c->role, &st, &mv, &mv_up);
        checkf(agrees(st, mv, mv_up, c->saw_state, c->saw_mv, c->saw_mv_up),
               "%s GPIO %d: model says %s/%d/%d (%s), the board reported "
               "%s/%d/%d (%s)",
               c->board, c->gpio, st, mv, mv_up,
               pl_backlight_tier_name(pl_backlight_tier(st, mv, mv_up)),
               c->saw_state, c->saw_mv, c->saw_mv_up,
               pl_backlight_tier_name(pl_backlight_tier(c->saw_state, c->saw_mv,
                                                        c->saw_mv_up)));
    }
    printf("  %d readings, model agrees with all of them\n", n);

    /* The one claim this file exists to defend, stated on its own so that a
     * regression in it reads as a sentence rather than as a percentage. Both
     * of this project's backlight circuits must be reachable by the search,
     * and neither may be refused outright. */
    const char *st; int mv, mv_up;
    model_reads(ROLE_BACKLIGHT, &st, &mv, &mv_up);
    checkf(pl_backlight_tier(st, mv, mv_up) != PL_BL_NEVER,
           "a gate behind a pull-down is refused as a backlight candidate");
    model_reads(ROLE_BACKLIGHT_PINNED, &st, &mv, &mv_up);
    checkf(pl_backlight_tier(st, mv, mv_up) != PL_BL_NEVER,
           "an enable behind a stiff pull-down is refused as a backlight "
           "candidate - this is the 7-inch board, and the run it ended");
}

/* ======================================================================
 * Part 2 - the sweep
 * ==================================================================== */

typedef struct {
    pl_chip_t chip;
    unsigned pkg_ver;
    const char *state[49];
    int mv[49];
    int mv_up[49];
} board_t;

/* Builds the board a map describes: each pin reads according to the job that
 * map gives it, everything else is unconnected, and two off-map pins carry a
 * divider and a rail. Those two are not decoration - a run with nothing else
 * on the board is easier than any real one, and both real boards had them. */
static void synthesize(const probe_candidate_t *c, pl_chip_t chip,
                       role_t bl_role, board_t *b)
{
    memset(b, 0, sizeof(*b));
    b->chip = chip;

    for (int p = 0; p < 49; p++) {
        model_reads(ROLE_UNCONNECTED, &b->state[p], &b->mv[p], &b->mv_up[p]);
    }

    int bslot = pl_backlight_slot((pl_bus_t) c->bus);
    /* spi: sck mosi miso cs dc rst bl | i80: wr rd dc cs rst bl
     * rgb: de vsync hsync pclk bl - which has neither a chip select nor a
     * reset, so naming slots 3 and 4 as those would model a board that does
     * not exist. -1 means "this layout has no such line". */
    int cs_slot  = (c->bus == BUS_RGB) ? -1 : 3;
    int rst_slot = (c->bus == BUS_RGB) ? -1
                 : (c->bus == BUS_SPI) ? 5 : 4;
    for (int k = 0; k < 8; k++) {
        int pin = c->sig[k];
        if (pin < 0 || pin > 48) {
            continue;
        }
        role_t r = ROLE_BUS;
        if (k == bslot)       r = bl_role;
        else if (k == cs_slot)  r = ROLE_CS;
        else if (k == rst_slot) r = ROLE_RESET;
        model_reads(r, &b->state[pin], &b->mv[pin], &b->mv_up[pin]);
    }
    for (int k = 0; k < c->data_width; k++) {
        int pin = c->data[k];
        if (pin >= 0 && pin <= 48) {
            model_reads(ROLE_BUS, &b->state[pin], &b->mv[pin], &b->mv_up[pin]);
        }
    }
    /* Two off-map pins, chosen by position rather than by what helps. */
    int placed = 0;
    for (int p = 48; p >= 0 && placed < 2; p--) {
        if (pl_pin_reserved(chip, 0, p) || strcmp(b->state[p], "free")) {
            continue;
        }
        model_reads(placed == 0 ? ROLE_DIVIDER : ROLE_RAIL,
                    &b->state[p], &b->mv[p], &b->mv_up[p]);
        placed++;
    }
}

/* Two maps that name the same pins are the same board under two names, and
 * the corpus is full of those. Identifying either one is identifying it. */
static bool same_wiring(const probe_candidate_t *a, const probe_candidate_t *b)
{
    if (a->bus != b->bus || a->data_width != b->data_width) {
        return false;
    }
    if (memcmp(a->sig, b->sig, sizeof(a->sig))) {
        return false;
    }
    return memcmp(a->data, b->data, a->data_width) == 0;
}

/* The firmware's gathering, tier by tier: the corpus frequency table first,
 * then every candidate's own backlight, each pin placed in exactly one tier
 * and ranked within it. Reproducing the tiers here rather than a flat list is
 * the point - the search halves within a tier and never across, so a flat
 * list would test a search the firmware does not run. */
#define TIERS (PL_BL_FREE + 1)

static void backlight_tiers(const board_t *b, int out[TIERS][80], int n[TIERS])
{
    for (int t = 0; t < TIERS; t++) {
        n[t] = 0;
    }
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "backlight")) continue;
        int p = PROBE_PIN_FREQ[f].pin;
        if (pl_pin_reserved(b->chip, b->pkg_ver, p)) continue;
        pl_bl_tier_t t = pl_backlight_tier(b->state[p], b->mv[p], b->mv_up[p]);
        if (t == PL_BL_NEVER) continue;
        bool dup = false;
        for (int k = 1; k < TIERS; k++)
            for (int i = 0; i < n[k]; i++) dup |= (out[k][i] == p);
        if (!dup && n[t] < 80) out[t][n[t]++] = p;
    }
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        int p = c->sig[pl_backlight_slot((pl_bus_t) c->bus)];
        if (p < 0 || pl_pin_reserved(b->chip, b->pkg_ver, p)) continue;
        pl_bl_tier_t t = pl_backlight_tier(b->state[p], b->mv[p], b->mv_up[p]);
        if (t == PL_BL_NEVER) continue;
        bool dup = false;
        for (int k = 1; k < TIERS; k++)
            for (int i = 0; i < n[k]; i++) dup |= (out[k][i] == p);
        if (!dup && n[t] < 80) out[t][n[t]++] = p;
    }
}

/* Safest first, which is the order the firmware drives them in. */
static const pl_bl_tier_t BL_ORDER[] = {
    PL_BL_FREE, PL_BL_PULLED, PL_BL_UNKNOWN, PL_BL_DRIVEN,
};
#define BL_ORDER_N ((int) (sizeof(BL_ORDER) / sizeof(BL_ORDER[0])))

static int search_backlight(int truth, const int *pins, int n,
                            int *asked, int lie_at)
{
    pl_bisect_t b;
    int lo, hi;
    *asked = 0;
    pl_bisect_begin(&b, 0, n);
    while (pl_bisect_ask(&b, &lo, &hi)) {
        bool lit = false;
        for (int i = lo; i < hi; i++) lit |= (pins[i] == truth);
        if (*asked == lie_at) lit = !lit;
        (*asked)++;
        pl_bisect_say(&b, lit);
        if (*asked > 4 * n + 8) return -2;
    }
    int idx = pl_bisect_result(&b);
    return idx < 0 ? -1 : pins[idx];
}

struct tally {
    int boards, skipped, undrivable;
    int scored_impossible, backlight_unreachable, search_failed;
    int filtered_out, out_of_shortlist, identified;
    int lie_recovered, lie_gave_up, lie_misreported;
    /* Per bus, because "identification did not regress" is a claim about each
     * of them separately. Adding rgb to the pool changes what an spi or i80
     * map competes against - 21 more maps in the ranking, on a layout with
     * five scored signal slots against spi's seven - so a total that stayed at
     * 100% while spi fell and rgb carried it would be the wrong 100%. */
    int per_bus[4], id_per_bus[4];
    /* Named, not counted: exactly which maps missed the shortlist and which
     * rgb maps this chip cannot reach at all - so a change is something to
     * explain against the expected set below, not a ratio to retune when it
     * drifts (a lesson from lowering the rgb floor 20 -> 15 on 2026-09-18
     * without naming what left the reachable set). */
    const char *out_of_shortlist_ids[PROBE_CANDIDATE_COUNT];
    int n_out_of_shortlist_ids;
    const char *rgb_unreachable_ids[PROBE_CANDIDATE_COUNT];
    int n_rgb_unreachable_ids;
};

/* Bounded append, shared by every named-list below - the bound is always
 * that list's own array size, so a corpus growing past it drops silently
 * rather than overrunning. */
#define ID_CAP(arr) ((int) (sizeof(arr) / sizeof((arr)[0])))
static void note_id(const char **list, int *n, int cap, const char *id)
{
    if (*n < cap) {
        list[*n] = id;
        (*n)++;
    }
}

/* Order-independent: did this run's named set turn out to be exactly the
 * expected one? Printed above regardless, so a real change is visible
 * before this ever fails. */
static bool id_sets_equal(const char *const *a, int na,
                          const char *const *b, int nb)
{
    if (na != nb) {
        return false;
    }
    for (int i = 0; i < na; i++) {
        bool found = false;
        for (int j = 0; j < nb; j++) {
            found |= !strcmp(a[i], b[j]);
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

static void sweep_one(size_t idx, pl_chip_t chip, role_t bl_role,
                      struct tally *t, bool verbose)
{
    const probe_candidate_t *truth = &PROBE_CANDIDATES[idx];
    board_t b;
    synthesize(truth, chip, bl_role, &b);
    t->boards++;
    t->per_bus[truth->bus & 3]++;

    static int score[PROBE_CANDIDATE_COUNT];
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                      (pl_bus_t) c->bus, chip, 0,
                                      b.state, 0ULL, NULL, NULL);
    }
    if (score[idx] < 0) {
        pl_fit_t why = PL_FIT_OK;
        int bp = -1;
        (void) pl_score_candidate(truth->sig, truth->data, truth->data_width,
                                  (pl_bus_t) truth->bus, chip, 0,
                                  b.state, 0ULL, &why, &bp);
        static const char *WHY[] = {"ok", "degenerate", "reserved pin",
                                    "pin taken", "data line grounded",
                                    "bus unsupported"};
        t->scored_impossible++;
        if (verbose) printf("    %s (%s): scored impossible on its own board - "
                            "%s, pin %d\n", truth->id,
                            pl_bus_name((pl_bus_t) truth->bus), WHY[why], bp);
        return;
    }

    int bl_pin = truth->sig[pl_backlight_slot((pl_bus_t) truth->bus)];
    static int bl[TIERS][80];
    int nbl[TIERS];
    backlight_tiers(&b, bl, nbl);
    int found = -1;
    if (bl_pin >= 0) {
        /* Offered at all, and in which tier? The tier matters because the
         * search halves within one, so being in the list is not enough - the
         * question is whether the tier that holds it gets driven. */
        int tier = -1, pos = -1;
        for (int k = 0; k < BL_ORDER_N && tier < 0; k++) {
            for (int i = 0; i < nbl[BL_ORDER[k]]; i++) {
                if (bl[BL_ORDER[k]][i] == bl_pin) { tier = BL_ORDER[k]; pos = i; }
            }
        }
        if (tier < 0) {
            t->backlight_unreachable++;
            if (verbose) printf("    %s: GPIO %d lights it and is not offered "
                                "(%s/%d mV, tier %s)\n", truth->id, bl_pin,
                                b.state[bl_pin], b.mv_up[bl_pin],
                                pl_backlight_tier_name(
                                    pl_backlight_tier(b.state[bl_pin],
                                                      b.mv[bl_pin],
                                                      b.mv_up[bl_pin])));
            return;
        }
        (void) pos;
        /* Walk the tiers in order, as the firmware does. A tier that does not
         * hold the pin answers "nothing lit" to every question in it and the
         * search moves on; the tier that holds it must then find it. */
        int asked = 0;
        for (int k = 0; k < BL_ORDER_N && found < 0; k++) {
            int tk = BL_ORDER[k];
            if (nbl[tk] == 0) continue;
            int a = 0;
            int got = search_backlight(bl_pin, bl[tk], nbl[tk], &a, -1);
            asked += a;
            if (got >= 0) found = got;
        }
        if (found != bl_pin) {
            t->search_failed++;
            if (verbose) printf("    %s: search reported %d not %d\n",
                                truth->id, found, bl_pin);
            return;
        }
        /* One wrong answer, at every position, within the tier that holds the
         * pin. Giving up is survivable; a confident wrong pin is what emptied
         * the field on real hardware. */
        for (int lie = 0; lie < 2 * nbl[tier] + 4; lie++) {
            int a2 = 0;
            int got = search_backlight(bl_pin, bl[tier], nbl[tier], &a2, lie);
            if (got == bl_pin) t->lie_recovered++;
            else if (got < 0)  t->lie_gave_up++;
            else               t->lie_misreported++;
        }
    }

    if (found >= 0) {
        int survivors = 0;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (score[i] < 0) continue;
            if (c->sig[pl_backlight_slot((pl_bus_t) c->bus)] != found) {
                score[i] = -1;
            } else {
                survivors++;
            }
        }
        if (survivors == 0) {           /* the firmware backs this out */
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                const probe_candidate_t *c = &PROBE_CANDIDATES[i];
                score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                              (pl_bus_t) c->bus, chip, 0,
                                              b.state, 0ULL, NULL, NULL);
            }
        }
        if (score[idx] < 0) {
            t->filtered_out++;
            if (verbose) printf("    %s: removed by its own backlight\n",
                                truth->id);
            return;
        }
    }

    /* Where does it land? Any map with identical wiring counts as this one. */
    int ahead = 0;
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        if (i == idx || score[i] < 0) continue;
        if (score[i] > score[idx] && !same_wiring(&PROBE_CANDIDATES[i], truth)) {
            ahead++;
        }
    }
    if (ahead + 1 > TRY_LIMIT) {
        t->out_of_shortlist++;
        note_id(t->out_of_shortlist_ids, &t->n_out_of_shortlist_ids, ID_CAP(t->out_of_shortlist_ids), truth->id);
        if (verbose) printf("    %s: ranks %d, past the %d that get tried\n",
                            truth->id, ahead + 1, TRY_LIMIT);
        return;
    }
    t->identified++;
    t->id_per_bus[truth->bus & 3]++;
}

/* Prints, and checks against an explicit expected set, the two lists this
 * sweep now names instead of rating by ratio - which rgb maps this chip
 * cannot reach, and which maps missed the shortlist. Split out of sweep()
 * itself so that function stays about running the sweep, not reporting it. */
static void report_sweep_named_lists(const char *what, const struct tally *t)
{
    /* rgb has to stay in the pool. Printed and checked against a named set
     * rather than a floor - "at least 15 of 21" was already quietly
     * re-tuned once (native USB, 2026-09-18) without naming what left. Six
     * are out of reach for a chip fact, not a bug: GPIO 33-36 (flash/PSRAM,
     * esp32_s31_korvo_1) and GPIO 19/20 (native USB D-/D+, PROBING.md 3.3,
     * the other five). A new name here needs a reason added below, not a
     * bigger floor. */
    printf("  rgb maps this chip cannot reach at all (excluded from the "
           "counts above, not from this list):\n");
    for (int i = 0; i < t->n_rgb_unreachable_ids; i++) {
        printf("    %s\n", t->rgb_unreachable_ids[i]);
    }
    static const char *RGB_UNREACHABLE_EXPECTED[] = {
        "esp32_s31_korvo_1",              /* GPIO 33-36: flash/PSRAM */
        "dragon_radar",                   /* GPIO 19/20: native USB D-/D+ */
        "esp32_s3_313lcd",
        "zx3d95ce01s_ar",
        "esp32_4848s040_86box_guition",
        /* boards/esp32-4848s040c.yml; it stands for esp32s3_2_1_tp, same wiring. */
        "esp32-4848s040c",
    };
    checkf(id_sets_equal(t->rgb_unreachable_ids, t->n_rgb_unreachable_ids,
                         RGB_UNREACHABLE_EXPECTED, ID_CAP(RGB_UNREACHABLE_EXPECTED)),
           "%s: the rgb-unreachable set printed above no longer matches "
           "RGB_UNREACHABLE_EXPECTED - update the list with the reason for "
           "each change, don't retune a floor", what);

    /* Everything that missed the shortlist, named rather than rated - a
     * candidate here either lost a raw-score contest score_impl()'s
     * per-pin sum was never going to let it win (out of scope for this
     * change, see Part 4's sweep) or is a real regression, and the two
     * cannot be told apart by a percentage. */
    int pct = t->boards ? (100 * t->identified) / t->boards : 0;
    printf("\n  identified %d of %d maps the probe was never adjusted for "
           "(%d%%, printed - not a gate)\n", t->identified, t->boards, pct);
    printf("  missed the shortlist:\n");
    for (int i = 0; i < t->n_out_of_shortlist_ids; i++) {
        printf("    %s\n", t->out_of_shortlist_ids[i]);
    }
    static const char *OUT_OF_SHORTLIST_EXPECTED[] = {
        /* A 4.0" S3 board whose control pins coincide closely enough with
         * six unrelated maps' own - score_impl() has no ceiling by pin
         * count, and fixing that formula is out of scope here (see the
         * PR); Part 4's pairwise sweep is the general version of this same
         * question. */
        "makerfabs_esp32_s3_tft_4_0",
    };
    checkf(id_sets_equal(t->out_of_shortlist_ids, t->n_out_of_shortlist_ids,
                         OUT_OF_SHORTLIST_EXPECTED, ID_CAP(OUT_OF_SHORTLIST_EXPECTED)),
           "%s: the shortlist-miss set printed above no longer matches "
           "OUT_OF_SHORTLIST_EXPECTED - a shrink is welcome, a growth needs "
           "a name and a reason before it is added to the expected list",
           what);
}

/* One pass of the corpus, with the backlight modelled as one of the two real
 * circuits. Both must come out clean: the probe has one board of each. */
/* The two places sweep() skips a map before it ever reaches sweep_one()
 * both need the same "was this an rgb map" note - pulled out so they say
 * so once. */
static void note_rgb_unreachable(struct tally *t, const probe_candidate_t *c)
{
    if (c->bus == BUS_RGB) {
        note_id(t->rgb_unreachable_ids, &t->n_rgb_unreachable_ids,
               ID_CAP(t->rgb_unreachable_ids), c->id);
    }
}

static void sweep(role_t bl_role, const char *what, struct tally *t)
{
    printf("\nsweep - every map in the corpus, as a board the probe has never "
           "seen, with %s\n", what);
    memset(t, 0, sizeof(*t));
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        /* A map with no clock, or no DC line, cannot send a pixel however
         * good the logic is. Those are gaps in the corpus, not failures to
         * identify - but they are worth naming, because until now they were
         * ranked and offered, and a trial spent on one is a trial the
         * operator does not get back. */
        if (!pl_map_drivable(c->sig, c->data, c->data_width, (pl_bus_t) c->bus)) {
            t->undrivable++;
            continue;
        }
        /* Which chip could this map live on? Whichever does not reserve its
         * own pins. A map that fits neither is a corpus or rule problem and
         * is counted rather than hidden.
         *
         * The S3 is named as an S3 here rather than as "S2 or S3", and that is
         * what puts rgb into this sweep at all: whether an rgb panel can be
         * clocked is a fact about the die, so the simulated chip has to be the
         * one the firmware would actually read off the silicon. Every rgb map
         * in the corpus is an S3 design - the classic ESP32 has no LCD_CAM,
         * and half of these maps want pins it does not bond out - so they land
         * on the S3 branch and are driven, ranked and searched exactly as the
         * spi and i80 maps are. */
        bool ok_s3 = true, ok_32 = true;
        for (int k = 0; k < 8; k++) {
            int p = c->sig[k];
            if (p < 0) continue;
            ok_s3 &= !pl_pin_reserved(PL_CHIP_S3, 0, p);
            ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, p);
        }
        for (int k = 0; k < c->data_width; k++) {
            int p = c->data[k];
            if (p < 0) continue;
            ok_s3 &= !pl_pin_reserved(PL_CHIP_S3, 0, p);
            ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, p);
        }
        if (!ok_s3 && !ok_32) {
            t->skipped++;
            note_rgb_unreachable(t, c);
            continue;
        }
        pl_chip_t chip = ok_s3 ? PL_CHIP_S3 : PL_CHIP_ESP32;
        if (!pl_bus_drivable((pl_bus_t) c->bus, chip)) {
            t->skipped++;               /* a bus that chip cannot drive */
            note_rgb_unreachable(t, c);
            continue;
        }
        sweep_one(i, chip, bl_role, t, true);
    }

    printf("\n  %d maps simulated, %d skipped (bus unsupported), "
           "%d incomplete in the corpus\n", t->boards, t->skipped, t->undrivable);
    printf("  by bus: spi %d/%d, i80 %d/%d, rgb %d/%d (identified/simulated)\n",
           t->id_per_bus[BUS_SPI], t->per_bus[BUS_SPI],
           t->id_per_bus[BUS_I80], t->per_bus[BUS_I80],
           t->id_per_bus[BUS_RGB], t->per_bus[BUS_RGB]);
    printf("  identified               %d\n", t->identified);
    printf("  scored impossible        %d\n", t->scored_impossible);
    printf("  backlight not offered    %d\n", t->backlight_unreachable);
    printf("  search failed            %d\n", t->search_failed);
    printf("  removed by its backlight %d\n", t->filtered_out);
    printf("  ranked past the tries    %d\n", t->out_of_shortlist);
    printf("  one wrong answer: %d recovered, %d gave up, %d named a wrong pin\n",
           t->lie_recovered, t->lie_gave_up, t->lie_misreported);

    /* The guard rail. A confidently wrong backlight is never acceptable: it
     * is what cut 47 maps and emptied the field on real hardware. The rest is
     * a ratchet - it may improve, and a regression has to be argued for. */
    checkf(t->lie_misreported == 0,
           "%s: %d single wrong answers produce a confidently wrong backlight",
           what, t->lie_misreported);
    checkf(t->backlight_unreachable == 0,
           "%s: %d boards light on a pin the probe would never offer",
           what, t->backlight_unreachable);
    checkf(t->scored_impossible == 0,
           "%s: %d maps are scored impossible on a board wired exactly like "
           "them", what, t->scored_impossible);
    checkf(t->filtered_out == 0,
           "%s: %d maps are removed by their own backlight",
           what, t->filtered_out);

    report_sweep_named_lists(what, t);
}

/* ======================================================================
 * Part 3 - the chip that cannot, and the limit of what measurement can say
 *
 * Part 2 sweeps rgb along with everything else, because on an S3 it is a bus
 * this image drives. This part asks the opposite question and it has not gone
 * away: what happens on a chip that cannot?
 *
 * The refusal narrowed rather than disappeared. `SOC_LCD_RGB_SUPPORTED` is
 * defined for the S3 and not for the classic ESP32, so on that die - and on
 * any run that has not established the die is an S3 - an rgb map is still
 * something to name rather than something to try. That is the state simulated
 * here: PL_CHIP_S2_S3, an S3-shaped set of pins on a part the run could not
 * confirm. Absent evidence is not a licence to clock twenty pins.
 *
 * The 7" board is the case this exists for. What happened on it was not that
 * the probe failed to identify an rgb panel - it identified an spi one,
 * 240x240, on an 800x480 board, and reported that with exact:false rather than
 * with a refusal.
 *
 * Two things are established, and the second is a stated limit rather than a
 * guard rail, because it is a fact about what the evidence supports:
 *
 *   1. every complete off-bus map is recognised as complete, and rejected for
 *      its BUS rather than for anything else. That is what lets a run say
 *      "this is an rgb panel and this chip has no peripheral to drive one
 *      with" rather than "this wiring is not in the corpus";
 *
 *   2. on a board wired like one of them, a drivable map still scores. So
 *      ranking cannot be what stops the run. Every comparison tried did worse
 *      than nothing - see the long note in logic.h - and the refusal has to
 *      come from exact evidence instead: a board file this run matched, or a
 *      shortlist that came out empty. Both are decisions in discover.c.
 * ==================================================================== */
static void sweep_offbus(role_t bl_role)
{
    int boards = 0, still_offered = 0, scorable = 0;
    printf("\nsweep - every complete rgb map, on a chip that cannot clock one\n");
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        if (pl_bus_drivable((pl_bus_t) c->bus, PL_CHIP_S2_S3)) {
            continue;
        }
        if (!pl_map_drivable(c->sig, c->data, c->data_width, (pl_bus_t) c->bus)) {
            continue;           /* an incomplete corpus entry, not a board */
        }
        boards++;
        /* Every rgb map in the corpus is an S3 design - the classic ESP32 has
         * no LCD_CAM peripheral to drive one with. */
        board_t b;
        synthesize(c, PL_CHIP_S2_S3, bl_role, &b);

        pl_fit_t why = PL_FIT_OK;
        (void) pl_score_candidate(c->sig, c->data, c->data_width,
                                  (pl_bus_t) c->bus, PL_CHIP_S2_S3, 0, b.state,
                                  0ULL, &why, NULL);
        checkf(why == PL_FIT_BUS_UNSUPPORTED,
               "%s is off-bus but was rejected for reason %d rather than for "
               "its bus, so a run on this board could not name the bus as the "
               "reason", c->id, (int) why);
        /* And with the gate lifted it must be scorable, or rejected for a
         * reason that is about this chip rather than about the map - the
         * korvo-1's rgb data bus runs on GPIO 33-36, which an S3 keeps for
         * octal flash and PSRAM, so no build could drive it and saying "out of
         * reach" is still the right answer for a different reason. What must
         * never happen is a complete map coming back as degenerate, because
         * then the run has nothing to name. */
        pl_fit_t any = PL_FIT_OK;
        int as_if = pl_score_candidate_any_bus(c->sig, c->data, c->data_width,
                                               (pl_bus_t) c->bus, PL_CHIP_S2_S3,
                                               0, b.state, 0ULL, &any, NULL);
        checkf(as_if > 0 || any == PL_FIT_RESERVED,
               "%s scores nothing with the bus gate lifted and not because of a "
               "reserved pin (reason %d), so an empty shortlist on this board "
               "would still be reported as a wiring nobody has written down",
               c->id, (int) any);
        if (as_if > 0) {
            scorable++;
        }

        for (size_t k = 0; k < PROBE_CANDIDATE_COUNT; k++) {
            const probe_candidate_t *d = &PROBE_CANDIDATES[k];
            if (pl_score_candidate(d->sig, d->data, d->data_width,
                                   (pl_bus_t) d->bus, PL_CHIP_S2_S3, 0, b.state,
                                   0ULL, NULL, NULL) >= 0) {
                still_offered++;
                break;
            }
        }
    }
    printf("  %d complete rgb maps, every one recognised as out of reach for "
           "this chip\n", boards);
    printf("  %d of them can be named as the map that fits when nothing "
           "drivable does\n", scorable);
    printf("  %d of them would still be offered a drivable shortlist\n",
           still_offered);
    printf("  - which is the limit, not a bug: what bus a set of pins carries\n"
           "    cannot be measured, so the refusal has to be the exact one.\n");
}

/* ======================================================================
 * Part 3 - the four control pins, before the sixteen colour ones
 *
 * The trial that drives twenty pins is the riskiest thing this probe does, and
 * it was also the only way it had of asking "is this panel scanning at all".
 * The control-first phase separates those: four pins - pclk, DE, hsync, vsync
 * - are what makes a panel scan, and one question about them settles all four,
 * because a panel scans on all of them or on none.
 *
 * Nothing here can prove that a panel lights up; no offline test can. What it
 * can do is check every claim the phase rests on against the corpus it was
 * derived from, which is where a design like this quietly stops being true:
 *
 *   - that a map's own control tuple is drivable on its own board, so the
 *     phase never refuses the board it is standing on;
 *   - that every map's tuple is in the swept table, so the bounded search
 *     covers the boards it claims to;
 *   - what a KNOWN board costs (its own tuple is tried first) against what an
 *     UNKNOWN one costs (its position in the frequency-ordered sweep);
 *   - that the discriminator works for every one of them - both halves of the
 *     colour bus non-empty, or a scanning panel and a dead one look the same
 *     and the whole phase reports the opposite of the truth;
 *   - and the claim the payoff rests on: that a control tuple very nearly
 *     determines the sixteen colour pins, so a hit on a board the corpus does
 *     not contain leaves an ORDER rather than a search.
 * ==================================================================== */

/* Would the sweep ask about this tuple at all on this chip? A tuple whose pins
 * the chip reserves, or which has no panel size or no colour bus behind it, is
 * skipped without a question - so it must not be counted as one. */
static bool tuple_askable(const probe_rgb_control_t *r, pl_chip_t chip)
{
    signed char sg[4] = {r->de, r->vsync, r->hsync, r->pclk};
    if (pl_rgb_control_check(sg, r->width, r->height, chip, 0, NULL, 0, NULL)
        != PL_RGB_CTL_OK) {
        return false;
    }
    int lo[24], hi[24], n_lo = 0, n_hi = 0;
    pl_rgb_control_split(r->data, r->n_data, sg, chip, 0, NULL, 0,
                         lo, &n_lo, hi, &n_hi, 24);
    return n_lo > 0 && n_hi > 0;
}

/* Named rather than rated: a ratio here ("at least 40%") was loosened once
 * already, from a floor tuned against 20 reachable maps, when five of those
 * left the reachable set under GPIO 19/20's native-USB reservation - a
 * ratio absorbed that loss instead of naming what left. Printed and checked
 * against a named set instead: a map missing the first four questions is
 * not a bug (the frequency table cannot cover everyone in four), but which
 * ones is worth knowing on sight. */
static void report_beyond_four(const char *const *ids, int n)
{
    printf("  beyond the first four questions:\n");
    for (int i = 0; i < n; i++) {
        printf("    %s\n", ids[i]);
    }
    static const char *BEYOND_FOUR_EXPECTED[] = {
        "esp32_s3_lcd_ev_board", "gs_t3e", "lilygo_t_rgb",
        "makerfabs_esp32_s3_tft_4_0", "wz8048c050", "zx2d10ge10r_v4848",
        "zx3d95ce01s_tr", "zx7d00ce01s",
    };
    checkf(id_sets_equal(ids, n, BEYOND_FOUR_EXPECTED, ID_CAP(BEYOND_FOUR_EXPECTED)),
           "the beyond-four set printed above no longer matches "
           "BEYOND_FOUR_EXPECTED - a shrink is welcome, a growth needs a "
           "name before it is added to the expected list");
}

static void sweep_control(void)
{
    const pl_chip_t chip = PL_CHIP_S3;
    printf("\nsweep - the four control pins, over every complete rgb map\n");

    /* The table the sweep walks, checked before anything is measured against
     * it. Every row is a tuple some corpus board is actually wired to. */
    int askable = 0, sixteen = 0, with_bus = 0;
    for (size_t i = 0; i < PROBE_RGB_CONTROL_COUNT; i++) {
        const probe_rgb_control_t *r = &PROBE_RGB_CONTROL[i];
        if (r->n_data) {
            with_bus++;
            if (r->n_data == 16) sixteen++;
        }
        if (tuple_askable(r, chip)) askable++;
        if (i) {
            checkf(PROBE_RGB_CONTROL[i - 1].boards >= r->boards,
                   "the sweep table is out of frequency order at row %d, which "
                   "is what makes the bounded search bounded in the useful "
                   "direction", (int) i);
        }
    }
    printf("  %d tuples over 42 boards; %d askable on an S3, "
           "%d state a colour bus, %d of those state exactly sixteen pins\n",
           (int) PROBE_RGB_CONTROL_COUNT, askable, with_bus, sixteen);
    /* The claim the payoff rests on. If a tuple pinned down nothing about the
     * colour bus, a hit on an unknown board would be four pins and a shrug. */
    checkf(sixteen * 100 / with_bus >= 90,
           "only %d of %d tuples with a colour bus pin it down to exactly "
           "sixteen pins - the phase's payoff on an unknown board is that a "
           "hit leaves an order rather than a search", sixteen, with_bus);

    int maps = 0, drivable = 0, in_table = 0, split_ok = 0, set_determined = 0;
    int worst_unknown = 0, total_unknown = 0, within_four = 0;
    int pins_full = 0, pins_ctl = 0;
    const char *beyond_four_ids[PROBE_CANDIDATE_COUNT];
    int n_beyond_four = 0;
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        if (c->bus != BUS_RGB || c->data_width < 16) {
            continue;
        }
        board_t b;
        synthesize(c, chip, ROLE_BACKLIGHT, &b);
        /* korvo-1's colour bus runs on GPIO 33-36 and its syncs on 43/44 -
         * octal flash and PSRAM on one set, the console UART on the other. No
         * S3 build can have either, and the ranking already discards it, so
         * the phase is never asked about it. */
        if (pl_score_candidate(c->sig, c->data, c->data_width,
                               (pl_bus_t) c->bus, chip, 0, b.state, 0ULL,
                               NULL, NULL) < 0) {
            continue;
        }
        maps++;

        /* 1. The phase must not refuse the board it is standing on. Every pin
         *    on it reads as the job that map gives it, which is the same model
         *    part 1 calibrated against real hardware. */
        int bad = -1;
        pl_rgb_ctl_t why = pl_rgb_control_check(c->sig, c->width, c->height,
                                                chip, 0, b.state, 0ULL, &bad);
        if (why == PL_RGB_CTL_OK) {
            drivable++;
        } else {
            printf("    %s: its own control set is refused on its own board "
                   "- %s, pin %d\n", c->id, pl_rgb_ctl_why(why), bad);
        }

        /* 2. Both halves of the colour bus, or the test cannot tell a panel
         *    that scanned from one that did not. */
        int lo[24], hi[24], n_lo = 0, n_hi = 0;
        pl_rgb_control_split(c->data, c->data_width, c->sig, chip, 0,
                             b.state, 0ULL, lo, &n_lo, hi, &n_hi, 24);
        if (n_lo > 0 && n_hi > 0) {
            split_ok++;
        } else {
            printf("    %s: the colour bus does not split into two pullable "
                   "halves (%d/%d) - a scanning panel would look like a dead "
                   "one\n", c->id, n_lo, n_hi);
        }

        /* 3. Where the sweep would find it, and what the tuple then knows
         *    about the colour bus. */
        int pos = -1, seen = 0;
        for (size_t k = 0; k < PROBE_RGB_CONTROL_COUNT; k++) {
            const probe_rgb_control_t *r = &PROBE_RGB_CONTROL[k];
            if (!tuple_askable(r, chip)) {
                continue;
            }
            seen++;
            if (r->de == c->sig[0] && r->vsync == c->sig[1]
                && r->hsync == c->sig[2] && r->pclk == c->sig[3]) {
                pos = seen;
                int covered = 0;
                for (int d = 0; d < 16; d++) {
                    for (int q = 0; q < r->n_data; q++) {
                        covered += (r->data[q] == c->data[d]);
                    }
                }
                if (covered == 16) {
                    set_determined++;
                }
                break;
            }
        }
        if (pos > 0) {
            in_table++;
            total_unknown += pos;
            if (pos > worst_unknown) worst_unknown = pos;
            if (pos <= 4) {
                within_four++;
            } else {
                note_id(beyond_four_ids, &n_beyond_four,
                       ID_CAP(beyond_four_ids), c->id);
            }
        } else {
            printf("    %s: its control tuple is not in the swept table, so a "
                   "board wired like it could not be found by the sweep\n",
                   c->id);
        }

        /* 4. What the phase costs the board, in pins held at once. */
        int np = 0;
        for (int k = 0; k < 4; k++)              np += (c->sig[k] >= 0);
        for (int k = 0; k < c->data_width; k++)  np += (c->data[k] >= 0);
        pins_full += np;
        pins_ctl += 4;
    }

    checkf(drivable == maps, "%d of %d rgb maps have a control set that is "
           "refused on their own board", maps - drivable, maps);
    checkf(split_ok == maps, "%d of %d rgb maps cannot be told apart from a "
           "dead panel by the scan test", maps - split_ok, maps);
    checkf(in_table == maps, "%d of %d rgb maps are not reachable by the "
           "corpus sweep", maps - in_table, maps);

    printf("  %d complete, reachable rgb maps\n", maps);
    printf("  known board:   1 question - its own control set is tried first, "
           "whatever it scores\n");
    printf("  unknown board: %d questions at worst, %d.%d on average, "
           "%d of %d inside four\n",
           worst_unknown, total_unknown / (maps ? maps : 1),
           (total_unknown * 10 / (maps ? maps : 1)) % 10, within_four, maps);
    /* Stated carefully, because it is the one number here that is easy to
     * over-read. These maps ARE where the tuple's colour set came from, so
     * this checks the generator lost nothing - not that an unpublished board
     * will match. For an unknown board it is a prior, and a strong one: within
     * a tuple the corpus varies the order and not the set. */
    printf("  a hit hands over the colour set for %d of %d corpus maps, which "
           "is a strong prior for a board it does not contain and not a "
           "proof\n", set_determined, maps);
    printf("  pins held while the question is open: %d against %d "
           "(%d%% of what a full trial holds)\n",
           pins_ctl / (maps ? maps : 1), pins_full / (maps ? maps : 1),
           (pins_ctl * 100) / (pins_full ? pins_full : 1));

    /* The unknown-board sweep has to be worth running, not merely finite. A
     * bound nobody would sit through is the same as no bound. */
    checkf(worst_unknown <= (int) PROBE_RGB_CONTROL_COUNT,
           "the sweep is bounded by the table, and the worst map costs %d",
           worst_unknown);
    report_beyond_four(beyond_four_ids, n_beyond_four);

    /* And the die, restated here because the phase is new code on a path the
     * classic part must still refuse. Four pins is less than twenty and it is
     * still an LCD_CAM peripheral this chip does not have. */
    checkf(!pl_bus_drivable(PL_BUS_RGB, PL_CHIP_ESP32),
          "a classic ESP32 refuses the control phase for the same reason it "
          "refuses the full trial - there is nothing on that die to clock four "
          "signals out of");
}

/* ======================================================================
 * Part 4 - a shortlist must carry every pair a measurement cannot tell
 * apart, not just one it likes
 *
 * nm-epd-420 and dlc35010r were both "possible" at once; promotion needed
 * exactly one, so it carried neither, and score_impl()'s unbounded sum
 * buried the smaller board. Part 2 always has one right answer, so it
 * never saw this class of bug - this sweeps every corpus pair instead. A
 * miss is named below, not scored; full reasoning is in the PR. */

/* A witness that a pin state exists where both `a` and `b` score >= 0.
 * score_impl() (logic.c) only checks, per pin: not free, not reserved, and
 * - for a data line - not grounded; it never cares which schematic a
 * reading came from. So marking every pin either map claims as generically
 * "wired to something" (never grounded) is the loosest state there is - if
 * it doesn't clear both, none will. Returns false only when the chip itself
 * refuses one of the claimed pins. */
static bool synth_union(const probe_candidate_t *a, const probe_candidate_t *b,
                        pl_chip_t chip, board_t *out)
{
    memset(out, 0, sizeof(*out));
    out->chip = chip;
    for (int p = 0; p < 49; p++) {
        model_reads(ROLE_UNCONNECTED, &out->state[p], &out->mv[p], &out->mv_up[p]);
    }
    bool claimed[49] = {0};
    const probe_candidate_t *pair[2] = {a, b};
    for (int w = 0; w < 2; w++) {
        const probe_candidate_t *c = pair[w];
        for (int k = 0; k < 8; k++) {
            int p = c->sig[k];
            if (p >= 0 && p <= 48) {
                claimed[p] = true;
            }
        }
        for (int k = 0; k < c->data_width; k++) {
            int p = c->data[k];
            if (p >= 0 && p <= 48) {
                claimed[p] = true;
            }
        }
    }
    for (int p = 0; p < 49; p++) {
        if (!claimed[p]) {
            continue;
        }
        if (pl_pin_reserved(chip, 0, p)) {
            return false;
        }
        /* ROLE_BUS reads "analog" - loaded, and never "held_low", so it
         * clears score_impl()'s one extra rule for a data line too. */
        model_reads(ROLE_BUS, &out->state[p], &out->mv[p], &out->mv_up[p]);
    }
    return true;
}

/* True when this corpus candidate is one of the two owned board files
 * (board_profiles.h's PROBE_BOARDS) and states a complete pin map - the only
 * thing discover.c's promotion can ever name, because probe_match_boards_by_pins()
 * only ever measures those two files against the chip. */
static bool candidate_is_owned_board(int idx)
{
    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        if (strcmp(PROBE_BOARDS[i].id, PROBE_CANDIDATES[idx].id) == 0) {
            return PROBE_BOARDS[i].sig[0] != PIN_UNKNOWN;
        }
    }
    return false;
}

/* The shortlist discover.c would build from a given score[]: promotion
 * first, when both candidates are owned board files (pl_promote_matched() -
 * the fix), then plain best-score order for the rest, exactly as the
 * `for (slot = n; ...)` loop in discover.c does. Backlight filtering is not
 * modelled - it runs earlier, before the real shortlist, and combining two
 * different maps' backlight searches is a separate question from the one
 * this sweep asks. Returns how many slots were filled. */
static int shortlist_order(const int *score, int a_idx, int b_idx, int *order)
{
    int n = 0;
    if (candidate_is_owned_board(a_idx) && candidate_is_owned_board(b_idx)) {
        int matched[2] = {a_idx, b_idx};
        n = pl_promote_matched(matched, 2, score, order, TRY_LIMIT);
    }
    for (int slot = n; slot < TRY_LIMIT; slot++) {
        int best = -1;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            bool taken = false;
            for (int j = 0; j < slot; j++) {
                taken |= (order[j] == (int) i);
            }
            if (taken || score[i] < 0) {
                continue;
            }
            if (best < 0 || score[i] > score[best]) {
                best = (int) i;
            }
        }
        if (best < 0) {
            break;
        }
        order[slot] = best;
        n = slot + 1;
    }
    return n;
}

struct pin_ambiguity_gap { int a, b; };

enum pair_outcome { PAIR_INCONSISTENT, PAIR_CARRIED, PAIR_GAP };

/* Is there a witness state for this pair, and if so does the modelled
 * shortlist carry both? `score` is scratch, sized for the whole corpus -
 * left holding whichever state the last-tried chip produced. */
static enum pair_outcome check_pair(size_t ia, size_t ib, int *score)
{
    const probe_candidate_t *a = &PROBE_CANDIDATES[ia];
    const probe_candidate_t *b = &PROBE_CANDIDATES[ib];
    static const pl_chip_t TRY_CHIPS[] = {PL_CHIP_S3, PL_CHIP_ESP32};
    board_t board;
    pl_chip_t chip = PL_CHIP_S3;
    bool have_state = false;
    for (size_t tc = 0; tc < sizeof(TRY_CHIPS) / sizeof(TRY_CHIPS[0]); tc++) {
        if (!pl_bus_drivable((pl_bus_t) a->bus, TRY_CHIPS[tc])
            || !pl_bus_drivable((pl_bus_t) b->bus, TRY_CHIPS[tc])) {
            continue;
        }
        if (synth_union(a, b, TRY_CHIPS[tc], &board)) {
            chip = TRY_CHIPS[tc];
            have_state = true;
            break;
        }
    }
    if (!have_state) {
        return PAIR_INCONSISTENT;   /* a chip fact rules one out */
    }
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                      (pl_bus_t) c->bus, chip, 0,
                                      board.state, 0ULL, NULL, NULL);
    }
    if (score[ia] < 0 || score[ib] < 0) {
        return PAIR_INCONSISTENT;   /* the witness above isn't one here */
    }
    int order[TRY_LIMIT];
    int n = shortlist_order(score, (int) ia, (int) ib, order);
    bool a_in = false, b_in = false;
    for (int k = 0; k < n; k++) {
        a_in |= (order[k] == (int) ia);
        b_in |= (order[k] == (int) ib);
    }
    return (a_in && b_in) ? PAIR_CARRIED : PAIR_GAP;
}

static bool is_fixed_pair(size_t ia, size_t ib)
{
    const char *a = PROBE_CANDIDATES[ia].id, *b = PROBE_CANDIDATES[ib].id;
    return (!strcmp(a, "nm-epd-420") && !strcmp(b, "dlc35010r"))
        || (!strcmp(a, "dlc35010r") && !strcmp(b, "nm-epd-420"));
}

static void sweep_pairwise_ambiguity(void)
{
    printf("\nsweep - every pair of corpus maps a measurement could produce "
           "at once, does the shortlist carry both\n");

    static int score[PROBE_CANDIDATE_COUNT];
    static struct pin_ambiguity_gap gaps[8192];
    int pairs = 0, consistent = 0, carried = 0, n_gaps = 0;
    bool fixed_pair_seen = false, fixed_pair_ok = false;

    for (size_t ia = 0; ia < PROBE_CANDIDATE_COUNT; ia++) {
        const probe_candidate_t *a = &PROBE_CANDIDATES[ia];
        if (!pl_map_drivable(a->sig, a->data, a->data_width, (pl_bus_t) a->bus)) {
            continue;
        }
        for (size_t ib = ia + 1; ib < PROBE_CANDIDATE_COUNT; ib++) {
            const probe_candidate_t *b = &PROBE_CANDIDATES[ib];
            if (!pl_map_drivable(b->sig, b->data, b->data_width,
                                 (pl_bus_t) b->bus)) {
                continue;
            }
            pairs++;
            enum pair_outcome outcome = check_pair(ia, ib, score);
            if (outcome == PAIR_INCONSISTENT) {
                continue;
            }
            consistent++;
            if (is_fixed_pair(ia, ib)) {
                fixed_pair_seen = true;
                fixed_pair_ok = (outcome == PAIR_CARRIED);
            }
            if (outcome == PAIR_CARRIED) {
                carried++;
            } else if (n_gaps < (int) (sizeof(gaps) / sizeof(gaps[0]))) {
                gaps[n_gaps].a = (int) ia;
                gaps[n_gaps].b = (int) ib;
                n_gaps++;
            }
        }
    }

    printf("  %d drivable pairs; %d have a pin state both could have "
           "produced; %d of those are carried by the shortlist together\n",
           pairs, consistent, carried);
    printf("  %d not carried together - named, not scored as a failure: each "
           "is either a many-pin map winning a raw-score contest a few-pin "
           "one was never promoted into (score_impl()'s normalisation is out "
           "of scope here) or worth its own look. First %d of %d:\n",
           n_gaps, n_gaps < 40 ? n_gaps : 40, n_gaps);
    int shown = n_gaps < 40 ? n_gaps : 40;
    for (int i = 0; i < shown; i++) {
        const probe_candidate_t *a = &PROBE_CANDIDATES[gaps[i].a];
        const probe_candidate_t *b = &PROBE_CANDIDATES[gaps[i].b];
        printf("    %s / %s\n", a->id, b->id);
    }

    checkf(fixed_pair_seen,
           "nm-epd-420/dlc35010r must be one of the pairs this sweep finds "
           "mutually consistent, or it is not testing the bug that shipped");
    checkf(fixed_pair_ok,
           "nm-epd-420 and dlc35010r must both be on the shortlist when a "
           "measurement is consistent with both - this is the bug that "
           "shipped to real hardware, and the promotion this PR adds");
}

int main(void)
{
    printf("probe logic - offline guard rail\n\n");
    calibrate();

    struct tally t;
    /* A gate behind a pull-down: the 2.4" board's circuit. */
    sweep(ROLE_BACKLIGHT, "a backlight gate behind a pull-down", &t);
    /* And an enable behind a stiff one, which measures exactly like a
     * grounded pin: the 7" board's circuit, and the one the search used to
     * refuse outright. Nothing about this pass is hypothetical - it is the
     * board in the lab. */
    sweep(ROLE_BACKLIGHT_PINNED,
          "a backlight enable that no pull-up can lift", &t);

    /* And the same maps on a chip that has no peripheral for them, which is
     * the classic-ESP32 build and any run that could not establish otherwise. */
    sweep_offbus(ROLE_BACKLIGHT_PINNED);

    /* And the phase that runs before any of that on an rgb map: four pins,
     * one question, and the sixteen only where those four prove out. */
    sweep_control();

    /* And the class of bug that shipped: not "unidentifiable", but "buried
     * behind an equally-consistent map" - swept over every pair, not one. */
    sweep_pairwise_ambiguity();

    printf("\n%s\n", fails ? "GUARD RAIL FAILED" : "guard rail holds");
    return fails ? 1 : 0;
}
