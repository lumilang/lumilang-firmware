/* @req HW-1
 *
 * Would the probe, as it stands, identify the two boards on the desk?
 *
 * The scoring, the reserved-pin rules and the backlight admission rule are the
 * firmware's own - this links against logic.c and reads the generated corpus,
 * so a change that breaks identification breaks this. What is modelled here is
 * the operator: the questions are answered the way each real board would make
 * someone answer them.
 *
 * HONESTY ABOUT THE MODELS. The per-pin measurements below are the ones the
 * boards actually reported, and there are not many of them - they reached the
 * logs incidentally, inside I2C notes, because the probe used to report only a
 * count of loaded pins. Everything marked INFERRED is my reconstruction from
 * that board's known wiring, not a reading. The probe now emits a {"t":"pin"}
 * line per pin for exactly this reason; when a fresh transcript arrives these
 * models should be replaced with it, and a result that depends on an INFERRED
 * pin is worth less than one that does not.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "board_profiles.h"
#include "logic.h"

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

/* ------------------------------------------------------------------ models */

typedef struct {
    const char *name;
    pl_chip_t chip;
    unsigned pkg_ver;
    const char *want_id;        /* the map that actually drew on this board */
    int backlight;              /* the pin that actually lights it */
    int bl_active;              /* 1 = high */
    int sda, scl;               /* touch bus, or -1 */
    const char *state[49];
    int mv[49];
    bool inferred[49];          /* my reconstruction, not a reading */
} model_t;

/* Fills every pin not named below. A panel's inputs are high-impedance and
 * damped rather than driven, which is what the real boards reported for the
 * lines that did get measured. */
static void fill(model_t *m, const char *rest)
{
    for (int p = 0; p < 49; p++) {
        if (!m->state[p]) {
            m->state[p] = rest;
            m->mv[p] = 0;
        }
    }
}

static void set(model_t *m, int pin, const char *st, int mv)
{
    m->state[pin] = st;
    m->mv[pin] = mv;
}

static void guess(model_t *m, int pin, const char *st, int mv)
{
    set(m, pin, st, mv);
    m->inferred[pin] = true;
}

/* Throws away everything I reconstructed and keeps only what the boards
 * actually reported. A result that survives this does not depend on my
 * guesses about the wiring; one that does not survive it is worth less than
 * it looks, and says so. */
static void measured_only(model_t *m)
{
    for (int p = 0; p < 49; p++) {
        if (m->inferred[p]) {
            m->state[p] = "free";
            m->mv[p] = -1;
        }
    }
}

/* 3.5" Elecrow CrowPanel, ESP32-S3. Identified on hardware: i80-16, ILI9488,
 * backlight 46, touch FT5x06 answering at 0x38 on 38/39. */
static void model_crowpanel(model_t *m)
{
    memset(m, 0, sizeof(*m));
    m->name = "3.5in CrowPanel (ESP32-S3)";
    m->chip = PL_CHIP_S2_S3;
    m->want_id = "dlc35010r";
    m->backlight = 46;
    m->bl_active = 1;
    m->sda = 38;
    m->scl = 39;
    /* MEASURED - from the run's I2C notes. */
    set(m, 19, "analog", 18);
    set(m, 20, "analog", 12);
    set(m, 17, "active", 490);          /* something drives this one */
    set(m, 18, "analog", 14);
    set(m, 15, "analog", 9);
    set(m, 16, "analog", 9);
    set(m, 13, "analog", 12);
    set(m, 14, "analog", 9);
    /* INFERRED - the rest of the panel bus, damped near ground like the lines
     * above, which are themselves part of it. */
    static const int bus[] = {47, 21, 12, 11, 10, 9, 3, 8, 7, 6, 5, 4, 45, 48, 46};
    for (size_t i = 0; i < sizeof(bus) / sizeof(bus[0]); i++) {
        if (!m->state[bus[i]]) {
            guess(m, bus[i], "analog", 10);
        }
    }
    set(m, 38, "held_high", 2800);      /* MEASURED as a live I2C bus */
    set(m, 39, "held_high", 2800);
    fill(m, "free");
}

/* 2.4" classic ESP32. The map that drew was tft_espi_setup22_ttgo_t4_v1_3:
 * SPI, sck 18 / mosi 23 / miso 12 / cs 27 / dc 32 / rst 5 / backlight 4. */
static void model_ttgo(model_t *m)
{
    memset(m, 0, sizeof(*m));
    m->name = "2.4in TTGO-T4-alike (ESP32)";
    m->chip = PL_CHIP_ESP32;
    m->want_id = "tft_espi_setup22_ttgo_t4_v1_3";
    m->backlight = 4;
    m->bl_active = 1;
    m->sda = m->scl = -1;               /* no I2C answered */
    /* MEASURED - from the run's I2C notes. Note GPIO4, the backlight: it
     * measures analog at ground, because a gate behind a pull-down damps the
     * pin rather than holding it. */
    set(m, 15, "analog", 0);
    set(m, 16, "free", -1);
    set(m,  4, "analog", 0);
    set(m,  5, "held_high", -1);
    set(m, 25, "held_high", 3100);      /* hard at the rail */
    set(m, 26, "analog", 597);          /* mid-rail: a divider */
    set(m, 27, "held_low", 0);
    /* INFERRED - the rest of the SPI bus and the SD card the operator
     * reported as a TF marking. The run counted 15 loaded pins and 5 free. */
    static const int bus[] = {18, 23, 12, 32, 19, 13, 14, 2, 33};
    for (size_t i = 0; i < sizeof(bus) / sizeof(bus[0]); i++) {
        if (!m->state[bus[i]]) {
            guess(m, bus[i], "analog", 5);
        }
    }
    fill(m, "free");
}

/* --------------------------------------------------------------- pipeline */

/* Mirrors the order discover.c runs its steps in. The decisions inside each
 * step are the firmware's own functions; what is reproduced here is only the
 * sequence, and any change to that sequence has to be made in both places. */

static int candidate_by_id(const char *id)
{
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        if (!strcmp(PROBE_CANDIDATES[i].id, id)) {
            return (int) i;
        }
    }
    return -1;
}

/* The pins the probe would offer as backlights, in the order it offers them. */
static int backlight_candidates(const model_t *m, int *out, int max)
{
    int n = 0;
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && n < max; f++) {
        if (strcmp(PROBE_PIN_FREQ[f].role, "backlight")) {
            continue;
        }
        int p = PROBE_PIN_FREQ[f].pin;
        if (pl_pin_reserved(m->chip, m->pkg_ver, p)) continue;
        if (m->sda >= 0 && (p == m->sda || p == m->scl)) continue;
        if (!pl_backlight_admits(m->state[p], m->mv[p])) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (out[k] == p);
        if (!dup) out[n++] = p;
    }
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT && n < max; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        int p = c->sig[pl_backlight_slot((pl_bus_t) c->bus)];
        if (p < 0 || pl_pin_reserved(m->chip, m->pkg_ver, p)) continue;
        if (!pl_backlight_admits(m->state[p], m->mv[p])) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= (out[k] == p);
        if (!dup) out[n++] = p;
    }
    return n;
}

/* The search, answered the way the board would answer it. */
static int search_backlight(const model_t *m, const int *pins, int n,
                            int *asked, int lie_at)
{
    pl_bisect_t b;
    int lo, hi;
    *asked = 0;
    pl_bisect_begin(&b, 0, n);
    while (pl_bisect_ask(&b, &lo, &hi)) {
        bool lit = false;
        for (int i = lo; i < hi; i++) {
            lit |= (pins[i] == m->backlight);
        }
        if (*asked == lie_at) {
            lit = !lit;             /* the answer that broke the real run */
        }
        (*asked)++;
        pl_bisect_say(&b, lit);
        if (*asked > 4 * n + 8) {
            return -2;              /* not terminating is its own failure */
        }
    }
    int idx = pl_bisect_result(&b);
    return idx < 0 ? -1 : pins[idx];
}

#define TRY_LIMIT 6

static void simulate(model_t *m, const char *variant)
{
    printf("\n%s - %s\n", m->name, variant);

    unsigned long long taken = 0;
    if (m->sda >= 0) {
        taken |= (1ULL << m->sda) | (1ULL << m->scl);
    }

    /* --- 1. does the right map survive scoring at all? */
    int want = candidate_by_id(m->want_id);
    checkf(want >= 0, "%s is not in the corpus", m->want_id);
    if (want < 0) return;

    static int score[PROBE_CANDIDATE_COUNT];
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        const probe_candidate_t *c = &PROBE_CANDIDATES[i];
        score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                      (pl_bus_t) c->bus, m->chip, m->pkg_ver,
                                      m->state, taken, NULL, NULL);
    }
    pl_fit_t why = PL_FIT_OK;
    int blocking = -1;
    const probe_candidate_t *wc = &PROBE_CANDIDATES[want];
    (void) pl_score_candidate(wc->sig, wc->data, wc->data_width,
                              (pl_bus_t) wc->bus, m->chip, m->pkg_ver,
                              m->state, taken, &why, &blocking);
    checkf(score[want] >= 0, "%s is scored impossible (reason %d, pin %d)",
           m->want_id, (int) why, blocking);

    /* --- 2. is the backlight reachable, and does the search find it? */
    int bl[64];
    int nbl = backlight_candidates(m, bl, 64);
    bool offered = false;
    for (int i = 0; i < nbl; i++) offered |= (bl[i] == m->backlight);
    checkf(offered, "GPIO %d lights this board and is not among the %d "
                    "pins the probe would offer", m->backlight, nbl);

    int asked = 0;
    int found = offered ? search_backlight(m, bl, nbl, &asked, -1) : -1;
    checkf(found == m->backlight,
           "the search reported %d, not %d, after %d questions",
           found, m->backlight, asked);
    printf("  backlight: %d candidate pins, found GPIO %d in %d questions\n",
           nbl, found, asked);

    /* --- 3. the backlight filter, and the shortlist it leaves behind. */
    if (found >= 0) {
        int survivors = 0;
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
            const probe_candidate_t *c = &PROBE_CANDIDATES[i];
            if (score[i] >= 0
                && c->sig[pl_backlight_slot((pl_bus_t) c->bus)] != found) {
                score[i] = -1;
            } else if (score[i] >= 0) {
                survivors++;
            }
        }
        /* The firmware backs this filter out when it empties the field. */
        if (survivors == 0) {
            printf("  the backlight filter emptied the field - backing it out, "
                   "as the firmware does\n");
            for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
                const probe_candidate_t *c = &PROBE_CANDIDATES[i];
                score[i] = pl_score_candidate(c->sig, c->data, c->data_width,
                                              (pl_bus_t) c->bus, m->chip,
                                              m->pkg_ver, m->state, taken,
                                              NULL, NULL);
            }
        }
        checkf(score[want] >= 0,
               "the backlight filter removed %s, the map that actually drew",
               m->want_id);
        printf("  the backlight leaves %d map(s) of %d standing\n",
               survivors, (int) PROBE_CANDIDATE_COUNT);
    }

    /* --- 4. does it make the shortlist the operator is asked to try? */
    int rank = 0, ahead = 0;
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        if (score[i] > score[want]) ahead++;
    }
    rank = ahead + 1;
    checkf(rank <= TRY_LIMIT,
           "%s ranks %d of the survivors - past the %d maps that get tried",
           m->want_id, rank, TRY_LIMIT);
    printf("  shortlist: %s ranks %d (score %d), %d maps tried\n",
           m->want_id, rank, score[want], TRY_LIMIT);
}

int main(void)
{
    printf("probe simulation - would these boards be identified?\n");
    model_t a, b;

    model_crowpanel(&a);
    model_ttgo(&b);
    simulate(&a, "as measured, with the rest of the bus reconstructed");
    simulate(&b, "as measured, with the rest of the bus reconstructed");

    /* Again with nothing but the readings the boards actually gave. Fewer
     * loaded pins means lower scores for the right map as well as the wrong
     * ones, so this is the harder test, and it is the one whose result can be
     * trusted without a fresh per-pin transcript. */
    printf("\n--- measurements only, reconstruction discarded ---\n");
    model_crowpanel(&a);
    model_ttgo(&b);
    measured_only(&a);
    measured_only(&b);
    simulate(&a, "measured pins only");
    simulate(&b, "measured pins only");
    /* The recorded 3.5" run died on one wrong answer: "it blinked, but it is
     * dark now" about a group that could not contain the pin. Check that
     * neither board can be lost that way any more, whichever question it
     * happens on. */
    printf("\n--- one wrong answer during the backlight search ---\n");
    model_t *both[2] = {&a, &b};
    model_crowpanel(&a);
    model_ttgo(&b);
    for (int k = 0; k < 2; k++) {
        model_t *m = both[k];
        int bl[64];
        int nbl = backlight_candidates(m, bl, 64);
        int recovered = 0, lost = 0, misreported = 0;
        for (int lie = 0; lie < 2 * nbl + 4; lie++) {
            int asked = 0;
            int got = search_backlight(m, bl, nbl, &asked, lie);
            if (got == m->backlight) recovered++;
            else if (got < 0) lost++;
            else misreported++;
        }
        printf("  %s: %d recovered, %d gave up, %d named the wrong pin\n",
               m->name, recovered, lost, misreported);
        /* Giving up is survivable - the run carries on without the filter.
         * Naming the wrong pin is not: it cut 47 maps on a real board and
         * left the field empty. */
        checkf(misreported == 0,
               "%s: %d wrong answers produce a confidently wrong backlight",
               m->name, misreported);
    }

    printf("\n%s\n", fails ? "NOT identified - see above" : "both identified");
    return fails ? 1 : 0;
}
