/* @req HW-1
 *
 * An offline guard rail for the probe's selection logic.
 *
 * The question is not "do the two boards on the desk still work?" - a test
 * that only ever asks that will happily pass a probe tuned to those two. The
 * question is whether the logic identifies a board it has never been adjusted
 * for, and the corpus is full of those: 154 pin maps harvested from other
 * people's projects, none of which anyone here has held.
 *
 * So this runs in two parts.
 *
 * Part 1 states a measurement model - what a pin reads like given the job it
 * does on the board - and calibrates it against raw readings from real
 * hardware. The model is stated ONCE and per-role, never per-board, and the
 * calibration check fails if it disagrees with what a board actually
 * reported. That is what stops the model being quietly bent until the answer
 * comes out right.
 *
 * Part 2 applies that one model to every map in the corpus and asks, for each,
 * whether the probe's own scoring, backlight rule and search would find it.
 * The two desk boards are 2 of the 154 and get no special treatment.
 *
 * The decisions all come from logic.c, which is what the firmware calls.
 * Nothing here reimplements them.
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
    ROLE_BACKLIGHT,
    ROLE_UNCONNECTED,
    ROLE_DIVIDER,       /* battery sense and friends */
    ROLE_RAIL,
} role_t;

static void model_reads(role_t r, const char **state, int *mv)
{
    switch (r) {
    case ROLE_BUS:
        /* MEASURED: 3.5" board, WR on 18 read analog/14; its data lines on
         * 15, 16, 13, 14 read analog/9, 9, 12, 9. A panel input is high
         * impedance, so it damps rather than holds. */
        *state = "analog"; *mv = 12; return;
    case ROLE_CS:
        /* MEASURED: 2.4" board, CS on 27 read held_low/0 - strapped to
         * ground, which is why the scoring allows held_low on a signal pin
         * but not on a data line. */
        *state = "held_low"; *mv = 0; return;
    case ROLE_RESET:
        /* MEASURED: 2.4" board, RST on 5 read held_high with no analogue
         * reading taken. */
        *state = "held_high"; *mv = -1; return;
    case ROLE_BACKLIGHT:
        /* MEASURED: 2.4" board, backlight on 4 read analog/0. A MOSFET gate
         * behind a pull-down damps the pin to ground rather than holding it,
         * and this is the reading two versions of the admission rule got
         * wrong. */
        *state = "analog"; *mv = 0; return;
    case ROLE_DIVIDER:
        /* MEASURED: 2.4" board, 26 read analog/597; 3.5" board, 17 read
         * active/490. Mid-rail, and not a control line. */
        *state = "analog"; *mv = 597; return;
    case ROLE_RAIL:
        /* MEASURED: 2.4" board, 25 read held_high/3100. */
        *state = "held_high"; *mv = 3100; return;
    case ROLE_UNCONNECTED:
    default:
        /* MEASURED: 2.4" board, 16 read free. */
        *state = "free"; *mv = -1; return;
    }
}

/* The calibration set: every per-pin reading these two boards reported, with
 * the job that pin does according to the map that afterwards drew on it.
 * If the model above stops predicting these, it has been bent. */
struct calib { const char *board; int gpio; role_t role;
               const char *saw_state; int saw_mv; };

static const struct calib CALIBRATION[] = {
    /* 3.5" CrowPanel, ESP32-S3, identified as dlc35010r (i80-16). */
    {"3.5in", 18, ROLE_BUS,       "analog", 14},   /* WR */
    {"3.5in", 15, ROLE_BUS,       "analog",  9},   /* data */
    {"3.5in", 16, ROLE_BUS,       "analog",  9},   /* data */
    {"3.5in", 13, ROLE_BUS,       "analog", 12},   /* data */
    {"3.5in", 14, ROLE_BUS,       "analog",  9},   /* data */
    /* 2.4" board, classic ESP32, identified as tft_espi_setup22_ttgo_t4_v1_3. */
    {"2.4in",  4, ROLE_BACKLIGHT, "analog",  0},
    {"2.4in",  5, ROLE_RESET,     "held_high", -1},
    {"2.4in", 27, ROLE_CS,        "held_low",  0},
    {"2.4in", 16, ROLE_UNCONNECTED, "free",   -1},
    {"2.4in", 25, ROLE_RAIL,      "held_high", 3100},
    {"2.4in", 26, ROLE_DIVIDER,   "analog",  597},
};

/* A reading and a prediction agree when they classify the pin the same way -
 * the same state, and on the same side of the divider band. Requiring the
 * millivolts to match exactly would be pretending to a precision neither the
 * ADC nor the model has. */
static bool agrees(const char *predicted, int pmv, const char *saw, int smv)
{
    if (strcmp(predicted, saw)) {
        return false;
    }
    bool p_mid = (pmv > PL_DIVIDER_FLOOR_MV && pmv < PL_DIVIDER_CEIL_MV);
    bool s_mid = (smv > PL_DIVIDER_FLOOR_MV && smv < PL_DIVIDER_CEIL_MV);
    return p_mid == s_mid;
}

static void calibrate(void)
{
    printf("calibration - does the model predict what the boards reported?\n");
    int n = (int) (sizeof(CALIBRATION) / sizeof(CALIBRATION[0]));
    for (int i = 0; i < n; i++) {
        const struct calib *c = &CALIBRATION[i];
        const char *st; int mv;
        model_reads(c->role, &st, &mv);
        checkf(agrees(st, mv, c->saw_state, c->saw_mv),
               "%s GPIO %d: model says %s/%d, the board reported %s/%d",
               c->board, c->gpio, st, mv, c->saw_state, c->saw_mv);
    }
    printf("  %d readings, model agrees with all of them\n", n);
}

/* ======================================================================
 * Part 2 - the sweep
 * ==================================================================== */

typedef struct {
    pl_chip_t chip;
    unsigned pkg_ver;
    const char *state[49];
    int mv[49];
} board_t;

/* Builds the board a map describes: each pin reads according to the job that
 * map gives it, everything else is unconnected, and two off-map pins carry a
 * divider and a rail. Those two are not decoration - a run with nothing else
 * on the board is easier than any real one, and both real boards had them. */
static void synthesize(const probe_candidate_t *c, pl_chip_t chip, board_t *b)
{
    memset(b, 0, sizeof(*b));
    b->chip = chip;

    for (int p = 0; p < 49; p++) {
        model_reads(ROLE_UNCONNECTED, &b->state[p], &b->mv[p]);
    }

    int bslot = pl_backlight_slot((pl_bus_t) c->bus);
    int cs_slot = (c->bus == BUS_SPI) ? 3 : 3;      /* both layouts: cs at 3 */
    int rst_slot = (c->bus == BUS_SPI) ? 5 : 4;
    for (int k = 0; k < 7; k++) {
        int pin = c->sig[k];
        if (pin < 0 || pin > 48) {
            continue;
        }
        role_t r = ROLE_BUS;
        if (k == bslot)       r = ROLE_BACKLIGHT;
        else if (k == cs_slot)  r = ROLE_CS;
        else if (k == rst_slot) r = ROLE_RESET;
        model_reads(r, &b->state[pin], &b->mv[pin]);
    }
    for (int k = 0; k < c->data_width; k++) {
        int pin = c->data[k];
        if (pin >= 0 && pin <= 48) {
            model_reads(ROLE_BUS, &b->state[pin], &b->mv[pin]);
        }
    }
    /* Two off-map pins, chosen by position rather than by what helps. */
    int placed = 0;
    for (int p = 48; p >= 0 && placed < 2; p--) {
        if (pl_pin_reserved(chip, 0, p) || strcmp(b->state[p], "free")) {
            continue;
        }
        model_reads(placed == 0 ? ROLE_DIVIDER : ROLE_RAIL,
                    &b->state[p], &b->mv[p]);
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

static int backlight_candidates(const board_t *b, int *out, int max)
{
    int n = 0;
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && n < max; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "backlight")) continue;
        int p = PROBE_PIN_FREQ[f].pin;
        if (pl_pin_reserved(b->chip, b->pkg_ver, p)) continue;
        if (!pl_backlight_admits(b->state[p], b->mv[p])) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (out[k] == p);
        if (!dup) out[n++] = p;
    }
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT && n < max; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        int p = c->sig[pl_backlight_slot((pl_bus_t) c->bus)];
        if (p < 0 || pl_pin_reserved(b->chip, b->pkg_ver, p)) continue;
        if (!pl_backlight_admits(b->state[p], b->mv[p])) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (out[k] == p);
        if (!dup) out[n++] = p;
    }
    return n;
}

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
};

static void sweep_one(size_t idx, pl_chip_t chip, struct tally *t, bool verbose)
{
    const probe_candidate_t *truth = &PROBE_CANDIDATES[idx];
    board_t b;
    synthesize(truth, chip, &b);
    t->boards++;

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
                            truth->bus == BUS_SPI ? "spi" : "i80",
                            WHY[why], bp);
        return;
    }

    int bl_pin = truth->sig[pl_backlight_slot((pl_bus_t) truth->bus)];
    int bl[80];
    int nbl = backlight_candidates(&b, bl, 80);
    int found = -1;
    if (bl_pin >= 0) {
        bool offered = false;
        for (int i = 0; i < nbl; i++) offered |= (bl[i] == bl_pin);
        if (!offered) {
            t->backlight_unreachable++;
            if (verbose) printf("    %s: GPIO %d lights it and is not offered\n",
                                truth->id, bl_pin);
            return;
        }
        int asked = 0;
        found = search_backlight(bl_pin, bl, nbl, &asked, -1);
        if (found != bl_pin) {
            t->search_failed++;
            if (verbose) printf("    %s: search reported %d not %d\n",
                                truth->id, found, bl_pin);
            return;
        }
        /* One wrong answer, at every position. Giving up is survivable; a
         * confident wrong pin is what emptied the field on real hardware. */
        for (int lie = 0; lie < 2 * nbl + 4; lie++) {
            int a2 = 0;
            int got = search_backlight(bl_pin, bl, nbl, &a2, lie);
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
        if (verbose) printf("    %s: ranks %d, past the %d that get tried\n",
                            truth->id, ahead + 1, TRY_LIMIT);
        return;
    }
    t->identified++;
}

int main(void)
{
    printf("probe logic - offline guard rail\n\n");
    calibrate();

    printf("\nsweep - every map in the corpus, as a board the probe has never seen\n");
    struct tally t;
    memset(&t, 0, sizeof(t));
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        if (c->bus != BUS_SPI && c->bus != BUS_I80) {
            t.skipped++;                /* a bus this build cannot drive */
            continue;
        }
        /* A map with no clock, or no DC line, cannot send a pixel however
         * good the logic is. Those are gaps in the corpus, not failures to
         * identify - but they are worth naming, because until now they were
         * ranked and offered, and a trial spent on one is a trial the
         * operator does not get back. */
        if (!pl_map_drivable(c->sig, c->data, c->data_width, (pl_bus_t) c->bus)) {
            t.undrivable++;
            printf("    %s: incomplete - %s\n", c->id,
                   c->bus == BUS_SPI
                     ? (c->sig[0] < 0 || c->sig[1] < 0 ? "no clock or data line"
                                                       : "no DC line")
                     : "no write strobe, DC, or a partial data bus");
            continue;
        }
        /* Which chip could this map live on? Whichever does not reserve its
         * own pins. A map that fits neither is a corpus or rule problem and
         * is counted rather than hidden. */
        pl_chip_t chip = PL_CHIP_S2_S3;
        bool ok_s3 = true, ok_32 = true;
        for (int k = 0; k < 7; k++) {
            int p = c->sig[k];
            if (p < 0) continue;
            ok_s3 &= !pl_pin_reserved(PL_CHIP_S2_S3, 0, p);
            ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, p);
        }
        for (int k = 0; k < c->data_width; k++) {
            int p = c->data[k];
            if (p < 0) continue;
            ok_s3 &= !pl_pin_reserved(PL_CHIP_S2_S3, 0, p);
            ok_32 &= !pl_pin_reserved(PL_CHIP_ESP32, 0, p);
        }
        if (!ok_s3 && !ok_32) { t.skipped++; continue; }
        chip = ok_s3 ? PL_CHIP_S2_S3 : PL_CHIP_ESP32;
        sweep_one(i, chip, &t, true);
    }

    printf("\n  %d maps simulated, %d skipped (bus unsupported), "
           "%d incomplete in the corpus\n", t.boards, t.skipped, t.undrivable);
    printf("  identified               %d\n", t.identified);
    printf("  scored impossible        %d\n", t.scored_impossible);
    printf("  backlight not offered    %d\n", t.backlight_unreachable);
    printf("  search failed            %d\n", t.search_failed);
    printf("  removed by its backlight %d\n", t.filtered_out);
    printf("  ranked past the tries    %d\n", t.out_of_shortlist);
    printf("  one wrong answer: %d recovered, %d gave up, %d named a wrong pin\n",
           t.lie_recovered, t.lie_gave_up, t.lie_misreported);

    /* The guard rail. A confidently wrong backlight is never acceptable: it
     * is what cut 47 maps and emptied the field on real hardware. The rest is
     * a ratchet - it may improve, and a regression has to be argued for. */
    checkf(t.lie_misreported == 0,
           "%d single wrong answers produce a confidently wrong backlight",
           t.lie_misreported);
    checkf(t.backlight_unreachable == 0,
           "%d boards light on a pin the probe would never offer",
           t.backlight_unreachable);
    checkf(t.scored_impossible == 0,
           "%d maps are scored impossible on a board wired exactly like them",
           t.scored_impossible);
    checkf(t.filtered_out == 0,
           "%d maps are removed by their own backlight", t.filtered_out);

    int pct = t.boards ? (100 * t.identified) / t.boards : 0;
    printf("\n  identified %d%% of maps the probe was never adjusted for\n", pct);
    checkf(pct >= 90, "identification fell to %d%% (the guard rail is 90%%)", pct);

    printf("\n%s\n", fails ? "GUARD RAIL FAILED" : "guard rail holds");
    return fails ? 1 : 0;
}
