#pragma once
#ifndef DISCOVER_AMALGAMATION
#error "discover_backlight.inc is a part of the discover.c amalgamation, not a translation unit on its own"
#endif

/* The rest state, asked once per run. -1 until it has been. */
static int s_baseline = -1;

/* Three answers and two controls, and the one thing the list itself does not
 * show: "Permanently white" is a yes. The pin controls the panel and
 * something holds it lit when we let go, so the search scores it exactly like
 * a blink. Earlier versions offered finer distinctions and got worse answers
 * - a question nobody can answer quickly is answered wrongly. */
static const probe_option_t BL_CHANGED[] = {
    {"blink", "Blinking"},
    {"none",  "Not blinking"},
    {"on",    "Permanently white"},
    {"again", "Show me again"},
    {"stop",  "Stop"},
};
enum { BL_BLINKING = 0, BL_NOTHING = 1, BL_STEADY_ON = 2,
       BL_AGAIN = 3, BL_STOPPED = 4 };

/* The LED trap, moved out of the options and into the question. A run was lost
 * to GPIO2 - the onboard LED on most classic ESP32 modules - because
 * "something blinked" was true and there was no way to say it was not the
 * screen. Naming it here costs one clause and no extra button. */
static const char BL_BLINK_Q[] =
    "Watch the SCREEN - not any LED on the board. Is it blinking?";

/* No question was put, because nothing was being driven to ask about. */
#define BL_NOT_DRIVEN (-10)

/*
 * Drive a group, put the question, let go again.
 *
 * Returns the operator's answer, or BL_NOT_DRIVEN when the drive never
 * started - the outcome that has to exist, because an answer about a group
 * nobody was driving must never be scored. Both callers get that right here
 * by construction rather than by remembering to check. "Show me again" is
 * absorbed: it is the same group driven again.
 */
static int bl_drive_and_ask(const char *id, const int *pins, int n, int level)
{
    for (;;) {
        if (!blink_start(pins, n, level)) {
            return BL_NOT_DRIVEN;
        }
        int a = probe_ask(id, BL_BLINK_Q, PROBE_UI_BUTTONS, BL_CHANGED, 5,
                          120000);
        blink_stop();
        if (a != BL_AGAIN) {
            return a;
        }
    }
}

/* Nothing was driven, so nothing may be concluded and nothing may be asked.
 * Waits for whatever is still holding the pins; `spent` says the caller has
 * run out of attempts, and a false return means give up with no verdict -
 * which is a firmware failure and stays worded apart from "nothing lit the
 * panel", a finding about the board. */
static bool bl_undriven_wait(bool spent)
{
    if (spent) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the pins this question was "
                    "about could not be driven, so the search is stopping with "
                    "no verdict rather than reporting an absence it never "
                    "tested\"}");
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(BLINK_HALF_MS));
    return true;
}

/*
 * Which polarity lights it, and which chunk answered.
 *
 * Both are tried because driving high alone would only ever find an
 * active-high backlight. Chunking is forced by the drive cap rather than
 * chosen, and costs nothing: a chunk that responds has already localised the
 * pin to that chunk. Returns the level that lights the panel and sets the
 * chunk bounds, or -1.
 */
static int bl_polarity(const int *pins, int n, int *found_lo, int *found_hi)
{
    for (int try_level = 1; try_level >= 0; try_level--) {
        for (int base = 0; base < n; base += s_drive_cap) {
            int len = (n - base > s_drive_cap) ? s_drive_cap : n - base;
            int stalls = 0, a;
            for (;;) {
                a = bl_drive_and_ask("bl.polarity", &pins[base], len,
                                     try_level);
                if (a != BL_NOT_DRIVEN) {
                    break;
                }
                if (!bl_undriven_wait(++stalls >= PL_BISECT_DRIVE_TRIES)) {
                    return -1;
                }
            }
            if (a == BL_STOPPED || a < 0) {
                return -1;
            }
            if (a == BL_BLINKING || a == BL_STEADY_ON) {
                *found_lo = base;
                *found_hi = base + len;
                /* Steady-on still means these pins control it - the release is
                 * being overridden by a pull-up, which is a fact worth keeping
                 * rather than a reason to look elsewhere. */
                if (a == BL_STEADY_ON) {
                    probe_emitf("{\"t\":\"note\",\"msg\":\"permanently white "
                                "rather than blinking - the pin is in this "
                                "group and something holds it lit when we let "
                                "go, which is usually an external pull-up\"}");
                }
                return try_level;
            }
        }
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"neither polarity changed anything on "
                "any candidate pin, so the backlight is not on one of them - "
                "it may be always on, or behind an IO expander\"}");
    return -1;
}

/*
 * Returns the backlight pin, or -1 if it could not be established.
 *
 * The rest state has to be settled first: a panel that is already lit answers
 * "did it light up?" yes for whichever group was driven, so the search would
 * converge on whatever sat in the first half. Ask before touching anything,
 * and when it is already lit look for it going dark instead. Polarity is
 * bl_polarity()'s job.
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

    int found_lo = 0, found_hi = n;
    int level = bl_polarity(pins, n, &found_lo, &found_hi);
    if (level < 0) {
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
        int a = bl_drive_and_ask(hi - lo == 1 ? "bl.confirm" : "bl.glow",
                                 &pins[lo], hi - lo, level);
        if (a == BL_NOT_DRIVEN) {
            /* No question was asked, so nothing may be concluded about these
             * pins. Scoring the silence as "not blinking" is precisely the
             * defect this guards: it eliminated the one pin that could have
             * been the backlight, on a real board, because the pin was never
             * driven. */
            pl_bisect_undriven(&bs);
            if (!bl_undriven_wait(pl_bisect_stuck(&bs))) {
                return -1;
            }
            continue;
        }
        if (a == BL_STOPPED || a < 0) {
            return -1;
        }
        /* Blinking, having blinked, or steady on all mean the pin is here. */
        pl_bisect_say(&bs, a == BL_BLINKING || a == BL_STEADY_ON);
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

/* The operator said this glass has no lamp at all. Run-scoped, set once in
 * stage 4, and the reason it is module state rather than a local: the
 * backlight is looked for again from four later places, and a skip that only
 * covers the first one moves the dead end down the run instead of removing
 * it. @req HW-4 */
static bool s_bl_lampless;

void probe_backlight_set_lampless(bool lampless)
{
    s_bl_lampless = lampless;
}

/* Is there anything left to find? True once the pin is known, and also when
 * there was never a lamp to find. Every standing "the BACKLIGHT just came
 * on" option is counted off this, because an option that cannot do anything
 * is worse than no option. */
bool probe_backlight_settled(void)
{
    return s_bl_known || s_bl_lampless;
}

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
/* The three reasons not to go back at all, each said out loud. Split from
 * probe_backlight_retry() so the search itself reads as one thing; this is
 * the whole of "should we". */
static bool bl_retry_refused(void)
{
    /* probe_backlight_retry() is the one way back into find_backlight(), so
     * this is where "there is no lamp" has to hold: a dark trial on e-paper
     * is not evidence about a lamp, and the inference that sends every other
     * run back here does not apply to this one. @req HW-4 */
    if (s_bl_lampless) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"not going back to the backlight: "
                    "you said this is an e-paper panel, so there is no lamp to "
                    "find and a trial that showed nothing says nothing about "
                    "one. Bringing an EPD panel up is a separate piece of work "
                    "(HW-23) and this run does not do it.\"}");
        return true;
    }
    if (s_bl_known) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight is already known to "
                    "be on GPIO %d, so there is nothing to go back for\","
                    "\"pin\":%d}", s_bl_pin, s_bl_pin);
        return true;
    }
    if (s_bl_retried) {
        /* Once. A second pass over the same pins asks the same questions and
         * gets the same answers, and a loop that cannot end is worse than a
         * run that ends without a backlight. */
        probe_emitf("{\"t\":\"note\",\"msg\":\"the backlight search has already "
                    "been re-run once this session, so it is not run again - "
                    "the pins it would reconsider are the same ones\"}");
        return true;
    }
    return false;
}

/* A pin the retry may drive: ours to drive, and no other chip's output. */
static bool bl_field_ok(int p)
{
    return p >= 0 && p <= 48 && !probe_pin_is_dangerous(p)
        && !probe_pin_never_drive(p);
}

bool probe_backlight_retry(const char *reason, int hint)
{
    if (bl_retry_refused()) {
        return false;
    }

    /* The field: the hint first, then whatever the trials drove as a
     * backlight, then the pins the search set aside as reading grounded.
     * Nothing else - a retry that reconsiders everything is the search that
     * already failed. */
    int field[MAX_BL], n = 0;
    if (bl_field_ok(hint)) {
        field[n++] = hint;
    }
    for (int i = 0; i < s_bl_ntrial && n < MAX_BL; i++) {
        bool dup = !bl_field_ok(s_bl_trial[i]);
        for (int k = 0; k < n; k++) dup |= (field[k] == s_bl_trial[i]);
        if (!dup) field[n++] = s_bl_trial[i];
    }
    for (int i = 0; i < s_bl_nlast && n < MAX_BL; i++) {
        bool dup = !bl_field_ok(s_bl_last[i]);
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
