/* @req PLG-20
 * @req PLG-21
 * @req PLG-35
 *
 * What the clock face draws, for each of the three answers it can get.
 *
 *     python3 plugin/host/harness.py test clock-face
 *
 * The capability under this test is the real one: plugin/host/fakes/
 * fake_cap_time.c delegates to plugin/caps/cap_time/cap_time.c and scripts
 * only the panel behind it, so the tri-state below is composed by the same
 * code the board runs and cap_time_format() is the same strftime(). What is
 * not real is the SNTP client - there is not one on this tier - so a synced
 * clock here is set rather than received.
 *
 * The reason this suite exists at all is that a *render* cannot prove this
 * plugin. A host has a real clock, so a host render of a clock face shows a
 * plausible time whether or not any of the capability works; the only
 * assertion such a render supports is that the label contains a colon. Here
 * the panel behind the capability is scripted, so "it says --:-- because it
 * was told there is no time" is a thing a test can distinguish from "it says
 * --:-- because it computed one".
 *
 * The digits themselves are asserted by shape and not by value, deliberately:
 * the zone on this tier is the host's environment rather than the panel's
 * rule, so `14:05` would be an assertion about whoever ran the suite. What is
 * asserted is that a time appears at all, which is the property that was
 * false for this plugin's entire life until now.
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

/* Mid-2021, mid-year and mid-day, so no plausible zone moves it across a
 * boundary that would change the shape of what is drawn. */
#define AN_INSTANT 1625140800

static const char *shown(const char *key)
{
    const char *v = hp_state_str(key);
    return v ? v : "(nothing)";
}

/* One beat of this plugin's cadence. It arms plug_every(1000) on its first
 * tick, so from then on the runtime delivers tick() when the wakeup is due
 * and not once per LVGL pass - which is the whole point of arming one, and
 * which means a test that only calls hp_tick() sits at 33 ms a frame and
 * never reaches the plugin again. */
static void beat(void)
{
    hp_advance_ms(1100);
    hp_tick();
}

/* Boot, open, and let the face paint itself. The runtime renders an app with
 * no state when it opens it, so the plugin's own first paint is a tick
 * later - which is why hp_state_str() answers nothing until this has run. */
static void open_and_tick(void)
{
    hp_boot();
    hp_open("clock-face");
    hp_tick();
    beat();
}

/* ------------------------------------------------------------------------ */

static void an_image_whose_panel_registered_no_clock_says_so(void)
{
    fake_reset_all();
    open_and_tick();

    hp_eq_str(shown("time"), "--:--",
              "with nothing registered the face refuses to show a time - not "
              "1970, which is what the board's own clock would have said");
    hp_eq_str(shown("note"), "no network yet",
              "and it names the state it is actually in: nobody asked");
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
    hp_check(strcmp(shown("note"), "no network yet") != 0
                 && strcmp(shown("note"), "no answer from the time server") != 0,
             "and the note is the date rather than an excuse (it said: %s)",
             shown("note"));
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

static void the_face_redraws_when_the_minute_turns_and_not_before(void)
{
    fake_reset_all();
    fake_captime_answers(AN_INSTANT);
    open_and_tick();

    hp_render_reset();
    for (int i = 0; i < 8; i++) {
        beat();
    }
    hp_eq_int(hp_render_count(), 0,
              "eight ticks on a clock whose digits have not changed cost no "
              "renders: LumiLang rebuilds a document rather than mutating a "
              "label, so a refresh a second would be a full screen rebuild a "
              "second for a face that changes once a minute");

    fake_captime_answers(AN_INSTANT + 60);
    beat();
    hp_eq_int(hp_render_count(), 1,
              "and the minute turning costs exactly one");
}

int main(void)
{
    an_image_whose_panel_registered_no_clock_says_so();
    asked_and_unanswered_is_a_different_sentence();
    an_answer_puts_a_time_on_the_glass();
    a_plugin_that_wants_the_time_is_what_asks_for_it();
    the_face_redraws_when_the_minute_turns_and_not_before();
    return hp_done("clock-face");
}
