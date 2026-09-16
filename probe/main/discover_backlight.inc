#pragma once
#ifndef DISCOVER_AMALGAMATION
#error "discover_backlight.inc is a part of the discover.c amalgamation, not a translation unit on its own"
#endif

/* The rest state, asked once per run. -1 until it has been. */
static int s_baseline = -1;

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
