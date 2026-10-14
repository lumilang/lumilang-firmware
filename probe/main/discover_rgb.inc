#pragma once
#ifndef DISCOVER_AMALGAMATION
#error "discover_rgb.inc is a part of the discover.c amalgamation, not a translation unit on its own"
#endif

/* ---- rgb: attempting a bus instead of refusing it ----------------------
 * @req HW-5
 *
 * What makes this attemptable at all is that the host holds the geometry: the
 * S3's LCD_CAM peripheral clocks sixteen colour lines, three syncs and a pixel
 * clock out of a frame buffer, forever, and a pure RGB TCON either receives
 * that or does not. An ST7701 does not (@req HW-24, pl_panel_init_kind).
 *
 * For a panel that does scan, the failure hierarchy is sharp, and it is the
 * design:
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

/* spoken_for, plus the backlight if this run has proved one.
 *
 * spoken_for is built once at the top of probe_discover, before the backlight
 * search runs, so its verdict never reached these stages - and a corpus tuple
 * then pulled the confirmed lamp pin as a colour line, fighting the lamp
 * lighting the panel it was judging. Folded in here rather than at each call
 * site. Only sig[0..3] and the colour lines are filtered by it; the map's own
 * backlight is sig[4], which is what still lets the trial light the panel. */
static unsigned long long rgb_taken(unsigned long long spoken_for)
{
    int bl = -1;
    if (probe_backlight_verdict(&bl, NULL) && bl >= 0 && bl <= 48) {
        spoken_for |= 1ULL << bl;
    }
    return spoken_for;
}

/* @req HW-24
 * True when this map's controller will not scan without a register init that
 * this build cannot send, in which case it says so and nothing is driven.
 * Untestable is worth more than "nothing": it names what is missing, and it
 * leaves the candidate budget for maps a trial could settle. */
static bool rgb_needs_init_we_cannot_send(const probe_candidate_t *c)
{
    if (pl_panel_init_kind(c->controller) != PL_PANEL_INIT_SPI3) {
        return false;
    }
    const signed char *ip = c->init_spi;
    /* @req HW-31. The ST7701 init the panel sends is linked in here too. */
    if (pl_panel_init_pins_usable(ip) && pl_panel_init_sendable(c->controller)) {
        return false;
    }
    if (pl_panel_init_pins_usable(ip)) {
        probe_emitf("{\"t\":\"untestable\",\"id\":\"%s\",\"bus\":\"rgb\","
                    "\"controller\":\"%s\",\"init\":\"3-wire spi\",\"cs\":%d,"
                    "\"sck\":%d,\"mosi\":%d,\"msg\":\"this panel has a "
                    "controller, and it does not scan until a register init "
                    "has been sent to it on cs/sck/mosi %d/%d/%d. This build "
                    "sends none, so driving the map would leave the glass dark "
                    "whatever the pins and the timing are, and the answer "
                    "would say nothing about either. Not tried, rather than "
                    "tried and scored\"}",
                    c->id, c->controller, ip[0], ip[1], ip[2],
                    ip[0], ip[1], ip[2]);
        return true;
    }
    probe_emitf("{\"t\":\"untestable\",\"id\":\"%s\",\"bus\":\"rgb\","
                "\"controller\":\"%s\",\"init\":\"3-wire spi\","
                "\"pins_known\":false,\"msg\":\"this panel has a controller "
                "that does not scan until a register init reaches it over a "
                "3-wire bus, and this map does not record where that bus "
                "is%s. Not tried - a trial without the init measures the "
                "init, not the map\"}",
                c->id, c->controller,
                (ip[0] == PIN_OFFCHIP)
                  ? " - the corpus says it is behind an IO expander rather "
                    "than on GPIOs" : "");
    return true;
}

/* The two reasons a ranked rgb candidate is never driven: the run's budget is
 * spent, or its controller needs an init this build cannot send. Both say so,
 * and neither counts as an attempt - nothing was asked or risked. */
static bool rgb_skip_candidate(const probe_candidate_t *c)
{
    if (s_rgb_attempts >= PL_RGB_CANDIDATE_BUDGET) {
        probe_emitf("{\"t\":\"note\",\"id\":\"%s\",\"msg\":\"this run's rgb "
                    "discovery budget of %d candidates is already spent - not "
                    "driving this map. A guess already in hand is safer than "
                    "an unbounded number of blind ~20-pin trials\"}",
                    c->id, PL_RGB_CANDIDATE_BUDGET);
        return true;
    }
    return rgb_needs_init_we_cannot_send(c);
}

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
bool probe_rgb_consent(void)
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

bool probe_rgb_consented(void)
{
    return s_rgb_asked && s_rgb_allowed;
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

/* @req HW-4. "Wrong colours" is the order of the sixteen lines: named by
 * pl_colour_explain, confirmed in one question. Set when the fix is another
 * map on file, so the verdict carries its name. */
static const probe_candidate_t *s_rgb_renamed;

static const probe_candidate_t *rgb_named(const probe_candidate_t *c)
{
    const probe_candidate_t *n = s_rgb_renamed ? s_rgb_renamed : c;
    s_rgb_renamed = NULL;
    return n;
}

static const unsigned RGB_BAR[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};

/* The first of the three coloured stripes the operator says is not its own
 * colour, and what they saw there; -1 when all are right or they stopped. */
static int rgb_wrong_stripe(const probe_candidate_t *trial, int *seen)
{
    static const char *const WHERE[3] = {"LEFTMOST", "SECOND", "THIRD"};
    static probe_option_t hues[PL_HUE_N + 1];
    for (int h = 0; h < PL_HUE_N; h++) {
        hues[h].value = pl_hue_value(h);
        hues[h].label = pl_hue_label(h);
    }
    hues[PL_HUE_N].value = "stop";
    hues[PL_HUE_N].label = "Stop";
    for (int i = 0; i < 3; i++) {
        char q[160];
        snprintf(q, sizeof q, "The stripes should be red, green, blue, white. "
                 "What colour is the %s stripe?", WHERE[i]);
        int h = probe_ask("rgb.colour", q, PROBE_UI_BUTTONS, hues, PL_HUE_N + 1,
                          120000);
        if (h < 0 || h == PL_HUE_N) {
            return -1;
        }
        if (h != (int) pl_hue_of(pl_rgb565_through(RGB_BAR[i], trial->data,
                                                   trial->data))) {
            *seen = h;
            return i;
        }
    }
    return -1;
}

static bool on_file(const char *id)
{
    for (size_t f = 0; f < PROBE_BOARD_COUNT; f++) {
        if (strcmp(PROBE_BOARDS[f].id, id) == 0) {
            return true;
        }
    }
    return false;
}

/* Maps sharing this bus - same four control pins, another line order - board
 * files first: a schematic outranks a harvested map. */
#define RGB_ALT_MAX 6
static int rgb_same_bus(const probe_candidate_t *trial,
                        signed char alts[][16], const char **ids,
                        const probe_candidate_t **who)
{
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < PROBE_CANDIDATE_COUNT && n < RGB_ALT_MAX; i++) {
            const probe_candidate_t *a = &PROBE_CANDIDATES[i];
            if (on_file(a->id) != (pass == 0) || a->bus != BUS_RGB
                || memcmp(a->sig, trial->sig, 4) != 0
                || memcmp(a->data, trial->data, 16) == 0) {
                continue;
            }
            memcpy(alts[n], a->data, 16);
            ids[n] = a->id;
            who[n++] = a;
        }
    }
    return n;
}

/* Brings `fix` up and asks whether the stripes are right now: 1 yes, 0 no,
 * -1 stop or could not draw. */
static int rgb_try_colour_fix(const probe_candidate_t *trial,
                              const pl_rgb_timing_t *t,
                              const pl_colour_fix_t *fix,
                              const probe_candidate_t *alt,
                              probe_candidate_t *next, pl_rgb_timing_t *nt)
{
    static const probe_option_t OK[] = {
        {"yes", "Yes - red, green, blue, white"},
        {"no",  "No, still wrong"},
        {"stop", "Stop"},
    };
    *next = alt ? *alt : *trial;
    *nt = *t;
    if (alt) {
        next->sig[3] = trial->sig[3];       /* the clock this run proved */
        if (alt->width != trial->width || alt->height != trial->height) {
            (void) pl_rgb_timing(alt->width, alt->height, nt);
        }
    }
    memcpy(next->data, fix->data, 16);
    probe_emitf("{\"t\":\"fix\",\"apply\":\"data_order\",\"why\":\"%s\"}",
                fix->why);
    probe_panel_rgb_timing(nt);
    if (!probe_panel_up_candidate(next) || !probe_bars()) {
        return 0;
    }
    char q[200];
    snprintf(q, sizeof q, "Redrawn assuming %s. Left to right, are the "
             "stripes now red, green, blue, white?", fix->why);
    int a = probe_ask("rgb.colour.ok", q, PROBE_UI_BUTTONS, OK, 3, 120000);
    return a == 0 ? 1 : a == 1 ? 0 : -1;
}

static bool rgb_fix_colours(probe_candidate_t *trial, pl_rgb_timing_t *t)
{
    int seen = -1;
    int bar = rgb_wrong_stripe(trial, &seen);
    if (bar < 0) {
        return false;
    }
    static signed char alts[RGB_ALT_MAX][16];
    const char *ids[RGB_ALT_MAX];
    const probe_candidate_t *who[RGB_ALT_MAX];
    int n_alts = rgb_same_bus(trial, alts, ids, who);
    pl_colour_fix_t fix[PL_COLOUR_FIX_MAX];
    int n = pl_colour_explain(trial->data, (const signed char (*)[16]) alts,
                              ids, n_alts, RGB_BAR[bar], (pl_hue_t) seen, fix,
                              PL_COLOUR_FIX_MAX);
    const char *drawn = pl_hue_value(pl_hue_of(
        pl_rgb565_through(RGB_BAR[bar], trial->data, trial->data)));
    probe_emitf("{\"t\":\"colour\",\"stripe\":%d,\"drawn\":\"%s\",\"seen\":\"%s\","
                "\"explanations\":%d}", bar, drawn, pl_hue_value(seen), n);
    for (int i = 0, r = 0; i < n && i < 3 && r >= 0; i++) {
        const probe_candidate_t *alt = fix[i].alt >= 0 ? who[fix[i].alt] : NULL;
        if (alt && rgb_needs_init_we_cannot_send(alt)) {
            continue;
        }
        probe_candidate_t next;
        pl_rgb_timing_t nt;
        r = rgb_try_colour_fix(trial, t, &fix[i], alt, &next, &nt);
        if (r == 1) {
            *trial = next;
            *t = nt;
            s_rgb_renamed = alt;
            probe_emitf("{\"t\":\"verdict\",\"colour\":\"corrected\",\"why\":"
                        "\"%s\"}", fix[i].why);
            return true;
        }
    }
    probe_panel_rgb_timing(t);              /* back to what drew */
    if (probe_panel_up_candidate(trial)) {
        (void) probe_bars();
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"no correction this run knows "
                "explains a %s stripe where %s was drawn - the map is kept "
                "with its colour fault named, not fixed\"}",
                pl_hue_value(seen), drawn);
    return false;
}

/* @req HW-4. A line order to try next from what the stripes showed, built
 * into `out` from `cur` (reversed group) or the order that drew (`orig`, for
 * the absolute ones); false when nothing is left for that answer. `k` counts
 * the candidates already tried for it. */
static bool rgb_stripe_fix(probe_stripes_t st, int group, int k,
                           const probe_candidate_t *orig,
                           const probe_candidate_t *cur,
                           probe_candidate_t *out, const char **why)
{
    static const int LO[3] = {0, 5, 11}, N[3] = {5, 6, 5};
    *out = *orig;
    if (st == PROBE_STRIPES_REVERSED && group >= 0 && group < 3) {
        *out = *cur;
        for (int i = 0; i < N[group] / 2; i++) {
            signed char x = out->data[LO[group] + i];
            out->data[LO[group] + i] = out->data[LO[group] + N[group] - 1 - i];
            out->data[LO[group] + N[group] - 1 - i] = x;
        }
        *why = "that colour group's lines are in reverse order";
        return k < 3;                       /* one per group */
    }
    if (st == PROBE_STRIPES_ORDER && k < 2) {
        for (int i = 0; i < (k == 0 ? 5 : 8); i++) {
            int j = k == 0 ? 11 + i : 8 + i;
            out->data[i] = orig->data[j];
            out->data[j] = orig->data[i];
        }
        *why = k == 0 ? "the blue and red groups are exchanged"
                      : "the two bytes of the bus are exchanged";
        return true;
    }
    return false;
}

/* The k-th map sharing this bus, as the next order to try - past any whose
 * init this run cannot send; *k moves past what was used. */
static bool rgb_stripe_alt(int *kp, const probe_candidate_t *orig,
                           probe_candidate_t *out, const char **why)
{
    static signed char alts[RGB_ALT_MAX][16];
    const char *ids[RGB_ALT_MAX];
    const probe_candidate_t *who[RGB_ALT_MAX];
    int n = rgb_same_bus(orig, alts, ids, who), k = *kp;
    while (k < n && rgb_needs_init_we_cannot_send(who[k])) {
        k++;
    }
    if (k >= n) {
        return false;
    }
    *out = *orig;
    memcpy(out->data, alts[k], 16);
    *why = ids[k];
    *kp = k + 1;
    return true;
}

/* Bring `next` up on the timing that drew and draw nothing yet; false when it
 * would not come up. */
static bool rgb_show_order(const probe_candidate_t *next, const pl_rgb_timing_t *t,
                           const char *why)
{
    probe_emitf("{\"t\":\"fix\",\"apply\":\"data_order\",\"why\":\"%s\","
                "\"from\":\"stripes\"}", why);
    probe_panel_rgb_timing(t);
    return probe_panel_up_candidate(next);
}

#define RGB_STRIPE_ROUNDS 8

/* @req HW-4. Nothing is stored as the board's colour order until the
 * bit-stripes agree with it, because four solid bars pass two lines swapped
 * inside a channel, a reversed channel and a "fix" that reorders fourteen
 * lines. A stripe answer names a correction, each tried and looked at again;
 * if none agrees the order that drew is put back and the fault is named. 1
 * confirmed, 0 named and not fixed, -1 stop. */
static int rgb_stripes_confirm(probe_candidate_t *trial, const pl_rgb_timing_t *t)
{
    const probe_candidate_t orig = *trial;
    probe_candidate_t cur = orig, next;
    int tried[PROBE_STRIPES_UNDRAWN] = {0}, alt = 0, group = -1;
    for (int round = 0; round < RGB_STRIPE_ROUNDS; round++) {
        probe_stripes_t st = probe_stripes_ask(&group);
        if (st == PROBE_STRIPES_OK) {
            *trial = cur;
            return 1;
        }
        if (st == PROBE_STRIPES_STOP || st == PROBE_STRIPES_UNDRAWN) {
            if (st == PROBE_STRIPES_STOP) {
                return -1;
            }
            break;
        }
        const char *why = "";
        if (!rgb_stripe_fix(st, group, tried[st]++, &orig, &cur, &next, &why)
            && !rgb_stripe_alt(&alt, &orig, &next, &why)) {
            break;
        }
        cur = next;
        if (!rgb_show_order(&cur, t, why)) {
            break;
        }
    }
    *trial = orig;
    if (rgb_show_order(trial, t, "the order that drew, put back")) {
        (void) probe_bars();
    }
    probe_emitf("{\"t\":\"verdict\",\"bus\":\"lines_swapped\",\"id\":\"%s\","
                "\"note\":\"the stripes disagree with this line order and no "
                "correction this run knows made them agree - kept with that "
                "named, not confirmed\"}", trial->id);
    return 0;
}

/* The trial's verdict once its colours have been put right, or not - and
 * confirmed on the stripes either way. */
static rgb_try_t rgb_confirmed(probe_candidate_t *trial, pl_rgb_timing_t *t,
                               probe_candidate_t *fitted)
{
    int r = rgb_stripes_confirm(trial, t);
    *fitted = *trial;
    return r < 0 ? RGBT_STOP : r ? RGBT_DREW : RGBT_CLOSE;
}

static rgb_try_t rgb_colours(probe_candidate_t *trial, pl_rgb_timing_t *t,
                             probe_candidate_t *fitted)
{
    (void) rgb_fix_colours(trial, t);
    return rgb_confirmed(trial, t, fitted);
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
    probe_panel_rgb_control_init(c->controller, (const signed char *) c->init_spi);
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
                        rgb_taken(spoken_for));     /* @req HW-8 */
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
    probe_panel_rgb_control_init(NULL, NULL);   /* a bare tuple names no panel */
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
    if (!probe_rgb_consent()) {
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
                        r->data, r->n_data, state, chip, pkgver,
                        rgb_taken(spoken_for));     /* @req HW-8 */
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
                        "\"controller\":\"unknown - this sweep establishes "
                        "four pins, not a part number\",\"bus\":\"rgb\","
                        "\"partial\":true,"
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
                    "no panel resolution, and nothing on this bus reads one "
                    "back off the glass. The resolution is not a detail of the "
                    "driver, it IS the driver - nothing to send, map skipped\"}",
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

    if (!probe_rgb_consent()) {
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
                return rgb_confirmed(&trial, &t, fitted);
            }
            if (saw == PL_RGB_SAW_COLOURS) {
                /* Pixels are landing where they were addressed, which settles
                 * pclk, DE, both syncs and the whole timing at once. Only the
                 * order of the sixteen colour lines is left - corrected here
                 * and confirmed, or kept with the fault named. */
                return rgb_colours(&trial, &t, fitted);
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
