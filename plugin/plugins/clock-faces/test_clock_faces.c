/* @req PLG-20
 * @req PLG-21
 * @req PLG-35
 * @req UI-24
 * @req UI-25
 *
 * What the six-faced clock composes, what a tap does to it, and what it says
 * when it has no time.
 *
 *     python3 plugin/host/harness.py test clock-faces
 *
 * The capability under this test is the real one: plugin/host/fakes/
 * fake_cap_time.c delegates to plugin/caps/cap_time/cap_time.c and scripts
 * only the panel behind it, so the tri-state below is composed by the same
 * code the board runs and cap_time_format() is the same strftime(). What is
 * not real is the SNTP client - there is not one on this tier - so a synced
 * clock here is set rather than received.
 *
 * The reason this suite exists at all is the reason clock-face's did: a
 * *render* cannot prove this plugin. A host has a real clock, so a host
 * render of a clock face shows a plausible time whether or not any of the
 * capability works. Here the panel behind the capability is scripted, so "it
 * says --:-- because it was told there is no time" is a thing a test can
 * distinguish from "it says --:-- because it computed one".
 *
 * The digits are asserted by shape and not by value, deliberately: the zone
 * on this tier is the host's environment rather than the panel's rule, so
 * `14:05` would be an assertion about whoever ran the suite. The RELATION
 * between the digits and the rings is asserted by value, because that one is
 * a property of the composition and not of the zone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

/* Mid-2021, mid-year and mid-day, so no plausible zone moves it across a
 * boundary that would change the shape of what is drawn. */
#define AN_INSTANT 1625140800

/* How many faces this plugin carries. Stated here rather than read out of the
 * plugin so that adding a face is a visible edit in two places - which is the
 * point at which somebody has to decide whether the new one satisfies the
 * whole-set assertions below. */
#define FACES 6

static const char *shown(const char *key)
{
    const char *v = hp_state_str(key);
    return v ? v : "(nothing)";
}

static int shown_int(const char *key)
{
    const char *v = hp_state_str(key);
    return v ? atoi(v) : -1;
}

/* One beat of this plugin's cadence. It arms plug_every(1000) on its first
 * tick, so from then on the runtime delivers tick() when the wakeup is due
 * and not once per LVGL pass. */
/* Does the style class named `cls` carry `key`? Bounded to that class's own
 * braces, so "somewhere in the document" cannot pass for "in this class" -
 * which matters when the same key is set to the same value in a class next
 * to it. The documents are minified, so `cls` is written with its brace. */
static bool class_has(const char *doc, const char *cls, const char *key)
{
    const char *p = doc ? strstr(doc, cls) : NULL;
    if (!p) {
        return false;
    }
    const char *end = strchr(p, '}');
    const char *k = strstr(p, key);
    return end && k && k < end;
}

static void beat(void)
{
    hp_advance_ms(1100);
    hp_tick();
}

static void open_and_tick(void)
{
    hp_boot();
    hp_open("clock-faces");
    hp_tick();
    beat();
}

/* ------------------------------------------------------- what it composes */

static void an_image_whose_panel_registered_no_clock_says_so(void)
{
    fake_reset_all();
    open_and_tick();

    hp_eq_str(shown("time"), "--:--",
              "with nothing registered the face refuses to show a time - not "
              "1970, which is what the board's own clock would have said");
    hp_eq_str(shown("note"), "no network yet",
              "and it names the state it is actually in: nobody asked");
    hp_eq_int(shown_int("lost"), 2,
              "`lost` is 2 for never-asked, which is what every face's "
              "conditional style and hidden pair switch on");
}

static void asked_and_unanswered_is_a_different_sentence(void)
{
    fake_reset_all();
    fake_captime_waiting();
    open_and_tick();

    hp_eq_str(shown("time"), "--:--", "still no time, and still not 1970");
    hp_eq_str(shown("note"), "no answer from the time server",
              "the distinction the third state buys: a panel that asked and "
              "got nothing is a network with no route out, and a panel that "
              "never asked is a composition fault. A boolean would draw the "
              "same words for both");
    hp_eq_int(shown_int("lost"), 1,
              "and `lost` is 1 rather than 2, so the two failing states reach "
              "the document as two and not as one");
}

static void the_two_failing_states_are_two_pictures(void)
{
    fake_reset_all();
    fake_captime_waiting();
    open_and_tick();
    const char *waiting_note = shown("note");
    char kept[64];
    snprintf(kept, sizeof kept, "%s", waiting_note);
    int waiting_lost = shown_int("lost");

    fake_reset_all();
    open_and_tick();

    hp_check(strcmp(kept, shown("note")) != 0,
             "the two no-time states draw two different sentences (%s / %s). "
             "A change that drew the same thing for both would lose the only "
             "thing the panel had worth saying",
             kept, shown("note"));
    hp_check(waiting_lost != shown_int("lost"),
             "...and they reach the document as two different values of "
             "`lost`, so the ring is de-energised for both without the two "
             "being collapsed into one state");
    hp_check(shown("note")[0] != '\0',
             "neither of them draws nothing, which is the failure nobody "
             "files");
}

static void an_answer_puts_a_time_on_the_glass(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    const char *t = shown("time");
    hp_check(strcmp(t, "--:--") != 0,
             "with an answer the face shows a time (it said: %s)", t);
    hp_check(strlen(t) == 5 && t[2] == ':',
             "and it is HH:MM, through the capability's own strftime "
             "(it said: %s)", t);
    hp_eq_int(shown_int("lost"), 0,
             "`lost` is 0, which is what lights every ring and hides the "
             "sentence");
}

static void the_rings_and_the_digits_are_the_same_instant(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    const char *t = shown("time");
    int hh = (t[0] - '0') * 10 + (t[1] - '0');
    int mi = (t[3] - '0') * 10 + (t[4] - '0');

    hp_eq_int(shown_int("hh_n"), hh,
              "Orbit's hour ring carries the hour the digits carry - one "
              "strftime, not two that could straddle a second");
    hp_eq_int(shown_int("mm_n"), mi,
              "and its minute ring the minute");
    hp_eq_int(shown_int("h12m"), (hh % 12) * 60 + mi,
              "and Classical's hour dot is the same instant again, in minutes "
              "past twelve");
    hp_check(shown_int("ss") >= 0 && shown_int("ss") < 60,
             "and the sweep is a second of the minute (it said: %d)",
             shown_int("ss"));
}

static void a_plugin_that_wants_the_time_is_what_asks_for_it(void)
{
    fake_reset_all();
    fake_captime_waiting();
    hp_boot();

    hp_eq_int(fake_captime_sync_count(), 1,
              "init() calls cap_time_sync(). On a panel that is a no-op "
              "because the application asked at boot - but the request now "
              "has a name a plugin can reach, where it used to be reachable "
              "only from the Wi-Fi association callback");
}

/* --------------------------------------------------------------- the tap */

static void a_tap_moves_to_the_next_face(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    /* The pointer, not a copy: a face's document is a static const the
     * plugin embedded, so it outlives every call here. */
    const char *first = hp_doc();
    hp_check(first != NULL, "the plugin put a document on screen");

    hp_emit("face.next");
    hp_check(hp_doc() && first && strcmp(hp_doc(), first) != 0,
             "a tap answers with a DIFFERENT document. lumilang_load() "
             "compares the document text, so this is what makes the switch a "
             "rebuild rather than a patch of the face that was there");
}

static void a_full_cycle_comes_back_to_the_first_face(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    const char *seen[FACES];
    for (int i = 0; i < FACES; i++) {
        seen[i] = hp_doc();
        hp_check(seen[i] != NULL, "face %d put a document on screen", i);
        for (int j = 0; j < i; j++) {
            hp_check(strcmp(seen[i], seen[j]) != 0,
                     "face %d is not face %d - faces the tap cannot tell "
                     "apart would be one face with a counter", i, j);
        }
        hp_emit("face.next");
    }
    hp_check(hp_doc() && strcmp(hp_doc(), seen[0]) == 0,
             "%d taps come back to the face it started on: the cycle closes "
             "rather than running off the end of the table", FACES);
}

static void a_tap_redraws_even_though_the_second_has_not_turned(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    hp_render_reset();
    hp_emit("face.next");
    hp_eq_int(hp_render_count(), 1,
              "the tap asks for the screen exactly once. The composed state "
              "has not moved - it is the same second - so the redraw guard "
              "would have suppressed it; the document moved, and only the "
              "plugin knows that");
}

static void an_unknown_verb_changes_nothing(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    const char *before = hp_doc();
    hp_render_reset();
    hp_emit("face.previous");
    hp_emit("something.else");
    hp_eq_int(hp_render_count(), 0,
              "a verb this plugin does not own costs no render");
    hp_check(hp_doc() == before || !strcmp(hp_doc(), before),
             "...and does not move the face");
}

/* ------------------------------------------- every face, not just face one */

/* The assertion that a sixth face cannot be added past.
 *
 * It is structural - it reads the embedded documents rather than pixels - and
 * that is the honest limit of this tier: what it proves is that every face
 * carries the machinery UI-25 needs, not that the result is legible. The
 * legibility half is a render, and it is in the pull request rather than
 * here, because an LLM's reading of a screen is not a gate (see the `plugin`
 * skill).
 */
static void every_face_can_say_which_kind_of_no_time_this_is(void)
{
    fake_reset_all();
    fake_captime_waiting();
    open_and_tick();

    for (int i = 0; i < FACES; i++) {
        const char *doc = hp_doc();
        hp_check(doc && strstr(doc, "\"$\":\"lost\"") != NULL,
                 "face %d binds `lost`, so it can tell the two kinds of "
                 "no-time apart at all", i);
        hp_check(doc && strstr(doc, "\"$\":\"note\"") != NULL,
                 "face %d draws the sentence, in a label of its own rather "
                 "than in the digits-only face any numerals would use", i);
        /* The de-energised dial, one of two mechanisms. Halo/Orbit/Neonsweep
         * and Classical's dots swap to a class called `dead`; Recede's real
         * hands are hidden outright instead (the same guard the digit
         * faces' own label already uses) - both are "a face whose failure
         * state was still warm is the one mistake the design record
         * records catching", just built two different ways. */
        hp_check(doc && (strstr(doc, "\"then\":\"dead") != NULL ||
                         strstr(doc, "\"hidden\":{\"$\":\"lost\",\"ne\":0}") != NULL),
                 "face %d de-energises rather than staying lit with no time "
                 "behind it", i);
        hp_check(doc && strstr(doc, "\"emit\":\"face.next\"") != NULL,
                 "face %d is tappable, so the cycle cannot strand somebody on "
                 "one of them", i);
        /* And nothing that could be read as a time survives the failure.
         *
         * Routed on the arc-knob mechanism specifically, not on whether a
         * face binds `h12m`: Recede's hour hand binds it too, but is a real
         * `needle` line hidden by the same `hidden` guard the digit faces
         * use, not an arc's knob taken off by a `dead_*` class swap - one
         * more reason the two mechanisms cannot share a branch on "does this
         * face draw an hour geometrically" alone. Two dots (or a needle)
         * parked at zero would be a dial reading 12:00, a time somebody
         * could believe, and it would be indistinguishable from the same
         * face working at noon. */
        if (doc && strstr(doc, "\"arc-knob\":true")) {
            hp_check(class_has(doc, "\"dead_m\":{", "\"arc-knob\":false")
                     && class_has(doc, "\"dead_h\":{", "\"arc-knob\":false"),
                     "the dial's dead classes take the knob off, so its hands "
                     "are gone rather than parked at twelve");
        } else {
            hp_check(doc && strstr(doc, "\"hidden\":{\"$\":\"lost\",\"ne\":0}"),
                     "face %d hides its digits (or its needle hands) when "
                     "there is nothing behind them", i);
        }
        hp_emit("face.next");
    }
}

/* The three faces that write the time, and the two that draw it. */
static void a_face_either_writes_the_time_or_draws_it(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    int writes = 0, draws = 0;
    for (int i = 0; i < FACES; i++) {
        const char *doc = hp_doc();
        bool digits = doc && strstr(doc, "\"$\":\"time\"") != NULL;
        bool dial = doc && strstr(doc, "\"$\":\"h12m\"") != NULL;
        hp_check(digits || dial,
                 "face %d puts the current time on the glass somehow - as "
                 "digits, or as an hour bound to a dial. A face that does "
                 "neither is not a clock", i);
        writes += digits;
        draws += dial;
        hp_emit("face.next");
    }
    hp_eq_int(writes, FACES - 2, "four of the six write the time");
    hp_eq_int(draws, 2,
              "and two draw it: Classical's hour dot and Recede's hour "
              "needle are both bound to `h12m`, minutes past twelve, so "
              "each creeps the way a real hour hand creeps rather than "
              "jumping between markers");
}

static void every_face_shows_the_sentence_it_was_given(void)
{
    fake_reset_all();
    fake_captime_waiting();
    open_and_tick();

    for (int i = 0; i < FACES; i++) {
        hp_eq_str(shown("note"), "no answer from the time server",
                  "the sentence does not depend on which face is showing");
        hp_eq_str(shown("time"), "--:--",
                  "and no face invents digits it does not have");
        hp_eq_int(shown_int("ss"), 0,
                  "every ring is at zero with no time behind it: a dead face "
                  "holding the last second it saw would be drawing a number "
                  "it does not have");
        hp_eq_int(shown_int("h12m"), 0,
                  "...and so is the dial's hour, whose dot is hidden as well "
                  "rather than parked at twelve");
        hp_emit("face.next");
    }
}

/* ------------------------------------------------------------- the cadence */

static void the_face_asks_for_the_screen_once_a_second(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    hp_render_reset();
    for (int i = 0; i < 5; i++) {
        fake_captime_answers(AN_INSTANT + i + 1);
        beat();
    }
    hp_eq_int(hp_render_count(), 5,
              "five seconds is five redraws: the sweep moves every second by "
              "design, so the guard clock-face used to save fifty-nine ticks "
              "in sixty suppresses nothing here. It is kept because it is "
              "what makes a face without a sweep free again");
}

/* Classical draws no seconds, so it must not be redrawn sixty times a minute
 * for one. This is the assertion behind the factor of sixty: 15.3 M Ir/min
 * for a face that sweeps against 0.44 M for one that does not, and the only
 * thing that decides it is whether the composed state moved. */
static void a_face_with_no_seconds_is_not_redrawn_for_them(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();
    for (int i = 0; i < FACES - 1; i++) {
        hp_emit("face.next");       /* ...onto the last face, Classical */
    }

    hp_render_reset();
    for (int i = 1; i <= 20; i++) {
        fake_captime_answers(AN_INSTANT + i);   /* the clock really moves */
        beat();
    }
    hp_eq_int(hp_render_count(), 0,
              "twenty seconds pass under a face that draws no seconds and it "
              "asks for the screen not once. The state document still carries "
              "`ss` - one shape serves all six faces - but the value it "
              "carries is a constant, so the guard finds the string unmoved");

    fake_captime_answers(AN_INSTANT + 60);
    beat();
    hp_eq_int(hp_render_count(), 1,
              "and the minute turning costs exactly one, which is what makes "
              "this face three orders of magnitude quieter than the ones that "
              "sweep");
}

static void a_second_that_has_not_turned_costs_nothing(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    hp_render_reset();
    for (int i = 0; i < 8; i++) {
        beat();     /* the harness clock moves; the capability's answer does not */
    }
    hp_eq_int(hp_render_count(), 0,
              "eight ticks against a clock that has not moved cost no "
              "renders. That is the guard still doing its job, and it is what "
              "the last face - which may not sweep at all - will be free "
              "on");
}

/* @req UI-28 - answers "what if plug_every() were armed faster than 1000ms"
 * without actually rearming it: hp_tick() calls tick() directly, so this
 * calls it at a ~33ms (30/s) cadence the way a faster plug_every() would,
 * without needing a build with the constant changed.
 *
 * The prediction this checks: nothing, because build()'s guard compares the
 * composed STRING against what was last drawn, and the string only moves
 * when cap_time_format()'s answer does - once a second, no matter how often
 * tick() runs. The sweep a person sees between seconds is already the arc's
 * own lv_anim_t (lumilang/engine/lumilang.c, @req UI-28), retargeted once per
 * plug_refresh(); it is not driven by this plugin's own cadence. A faster
 * tick() would add wakeups and build() calls with nothing behind them. */
static void ticking_thirty_times_a_second_draws_no_more_often(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    hp_render_reset();
    for (int i = 0; i < 30; i++) {
        hp_tick();
    }
    hp_eq_int(hp_render_count(), 0,
              "30 ticks in one second, at the cadence a plug_every(33) would "
              "run, cost no renders - the same zero a single tick at today's "
              "1000ms cadence costs, because the guard is on the composed "
              "string and not on how often tick() itself is called");

    fake_captime_answers(AN_INSTANT + 1);
    hp_tick();
    hp_eq_int(hp_render_count(), 1,
              "the second's actual turn still costs exactly the one redraw a "
              "1/s cadence already pays for - so ticking thirty times a "
              "second reaches lumilang.c exactly as often as ticking once a "
              "second does, for thirty times the wakeups");
}

int main(void)
{
    an_image_whose_panel_registered_no_clock_says_so();
    asked_and_unanswered_is_a_different_sentence();
    the_two_failing_states_are_two_pictures();
    an_answer_puts_a_time_on_the_glass();
    the_rings_and_the_digits_are_the_same_instant();
    a_plugin_that_wants_the_time_is_what_asks_for_it();
    a_tap_moves_to_the_next_face();
    a_full_cycle_comes_back_to_the_first_face();
    a_tap_redraws_even_though_the_second_has_not_turned();
    an_unknown_verb_changes_nothing();
    every_face_can_say_which_kind_of_no_time_this_is();
    a_face_either_writes_the_time_or_draws_it();
    every_face_shows_the_sentence_it_was_given();
    the_face_asks_for_the_screen_once_a_second();
    a_face_with_no_seconds_is_not_redrawn_for_them();
    a_second_that_has_not_turned_costs_nothing();
    ticking_thirty_times_a_second_draws_no_more_often();
    return hp_done("clock-faces");
}
