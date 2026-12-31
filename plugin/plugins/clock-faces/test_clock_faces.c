/* @req PLG-20
 * @req PLG-21
 * @req PLG-25
 * @req PLG-35
 * @req UI-24
 * @req UI-25
 *
 * What the clock composes, what a tap does, what is kept, and what it says when it has no time.
 *
 *     python3 plugin/host/harness.py test clock-faces
 *
 * The time capability is the real one over a scripted panel (plugin/host/fakes/fake_cap_time.c), so "it shows no time
 * because it was told there is none" is told apart from a host whose own clock is right. The digits are asserted by
 * shape: the zone here is the host's. How they relate to the hands is asserted by value. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

/* 1 July 2021, midday, a Thursday of week 26: no zone moves it into another month or week. */
#define AN_INSTANT 1625140800
#define FACES 3

static const char *s_language;
static bool s_paper;
const char *plug_language(void) { return s_language; }
bool panel_display_is_epd(void) { return s_paper; }

static const char *shown(const char *key)
{
    const char *v = hp_state_str(key);
    return v ? v : "(nothing)";
}

static int shown_int(const char *key)
{
    const char *v = hp_state_str(key);
    return v ? atoi(v) : -99;
}

static void beat(void)
{
    hp_advance_ms(1100);
    hp_tick();
}

static void fresh(void)
{
    fake_reset_all();
    s_language = NULL;
    s_paper = false;
}

static void open_and_tick(void)
{
    hp_boot();
    hp_open("clock-faces");
    hp_tick();
    beat();
}

static void open_with_time(void)
{
    fake_captime_answers(AN_INSTANT);
    open_and_tick();
}

static void next(int times)
{
    while (times--) hp_emit("face.next");
}

/* ------------------------------------------------------- what it composes */

static void no_time_says_which_kind(void)
{
    fresh();
    open_and_tick();
    hp_eq_str(shown("note"), "no network yet", "nobody asked, and it says so");
    hp_eq_int(shown_int("lost"), 2, "`lost` is 2 for never asked");
    hp_eq_int(shown_int("ss"), -1, "and no seconds are drawn");
    hp_eq_str(shown("day"), "", "nor a date: 1 January 1970 is one somebody could believe");

    fresh();
    fake_captime_waiting();
    open_and_tick();
    hp_eq_str(shown("note"), "no answer from the time server", "asked and unanswered is a different sentence");
    hp_eq_int(shown_int("lost"), 1, "and another value of `lost`");

    s_language = "de-DE";
    beat();
    hp_eq_str(shown("note"), "keine Antwort vom Zeitserver", "in German on a German panel");
}

static void the_figures_the_hands_and_the_date_are_one_instant(void)
{
    fresh();
    open_with_time();
    int hm = shown_int("hm");
    char digits[64];
    snprintf(digits, sizeof digits, "[%d,%d,%d,%d]", hm / 600, hm / 60 % 10, hm % 60 / 10, hm % 10);
    hp_check(hm > 0 && hm < 1440, "the minutes since midnight turn the hands (%d)", hm);
    hp_check(hp_state() && strstr(hp_state(), digits), "the four figures are the time the hands show (%s)", hp_state());
    hp_check(shown_int("ss") >= 0 && shown_int("ss") < 60, "a second of the minute (%d)", shown_int("ss"));
    hp_eq_int(shown_int("lost"), 0, "the sentence is hidden");
    hp_eq_str(shown("mon"), "Jul", "the month");
    hp_eq_str(shown("week"), "Week 26", "the ISO week");
    hp_check(!strcmp(shown("wd"), "Thu") || !strcmp(shown("wd"), "Fri"), "the weekday (%s)", shown("wd"));

    s_language = "de";
    beat();
    hp_eq_str(shown("week"), "KW 26", "the week in German");
    hp_check(!strcmp(shown("day"), "1.") || !strcmp(shown("day"), "2."), "and the day with its point (%s)", shown("day"));
    fake_captime_answers(1614600000);   /* 1 March 2021 */
    beat();
    hp_eq_str(shown("mon"), "März", "an umlaut reaches the glass whole");
}

static void it_asks_for_the_time(void)
{
    fresh();
    fake_captime_waiting();
    hp_boot();
    hp_eq_int(fake_captime_sync_count(), 1, "init() calls cap_time_sync()");
}

/* --------------------------------------------------------------- the tap */

static void a_tap_walks_the_faces_and_comes_back(void)
{
    fresh();
    open_with_time();
    const char *figures = hp_doc();
    for (int page = 0; page < FACES; page++) {
        hp_eq_int(shown_int("page"), page, "the lit dot is the face shown");
        hp_eq_int(shown_int("night"), page == 2, "the third is the night face");
        hp_check(hp_doc() && (strcmp(hp_doc(), figures) != 0) == (page == 1), "the dial is a document of its own (%d)", page);
        hp_render_reset();
        next(1);
        hp_eq_int(hp_render_count(), 1, "a tap draws once, though the second has not turned");
    }
    hp_eq_int(shown_int("page"), 0, "and the third tap is back at the first");
    hp_render_reset();
    hp_emit("face.previous");
    hp_eq_int(hp_render_count(), 0, "a verb it does not own costs nothing");
}

static void every_face_can_show_no_time(void)
{
    fresh();
    fake_captime_waiting();
    open_and_tick();
    for (int page = 0; page < FACES; page++) {
        const char *doc = hp_doc();
        hp_check(doc && strstr(doc, "\"text\":\"{note}\""), "face %d draws the sentence", page);
        hp_check(doc && strstr(doc, "\"hidden\":\"{lost != 0}\""), "face %d hides figures or hands with no time behind them", page);
        hp_check(doc && strstr(doc, "\"emit\":\"face.next\""), "face %d can be left", page);
        hp_check(doc && !strstr(doc, "pressed"), "face %d is not redrawn by a finger: a slow panel would miss the swipe to Settings or home", page);
        hp_eq_str(shown("note"), "no answer from the time server", "the sentence does not depend on the face");
        hp_eq_int(shown_int("hm"), 0, "nothing holds a time it does not have");
        next(1);
    }
}

/* ------------------------------------------------------------ the choice */

static void the_choice_outlives_a_restart(void)
{
    fresh();
    open_with_time();
    next(1);
    hp_check(!fake_keep_peek("clock-faces", "face", NULL), "a tap alone writes nothing: somebody may be passing through");
    for (int i = 0; i < 5; i++) beat();
    hp_eq_str(fake_keep_peek("clock-faces", "face", NULL), "1", "a face left up for five seconds is kept");
    open_and_tick();
    hp_eq_int(shown_int("page"), 1, "and is the one a restart comes back on");
}

static void a_kept_value_it_cannot_use_is_the_first_face(void)
{
    static const char *const BAD[] = { "", "3", "9", "x", "11", "-1" };
    for (unsigned i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        fresh();
        fake_keep_seed("clock-faces", "face", BAD[i]);
        open_with_time();
        hp_eq_int(shown_int("page"), 0, "anything but a face's number opens the figures");
    }
}

/* ------------------------------------------------------------ the cadence */

static int renders_over(int seconds, int from)
{
    hp_render_reset();
    for (int i = 1; i <= seconds; i++) {
        fake_captime_answers(AN_INSTANT + from + i);
        beat();
    }
    return hp_render_count();
}

static void it_draws_only_when_something_moved(void)
{
    fresh();
    open_with_time();
    hp_eq_int(renders_over(5, 0), 5, "the figures' line moves every second");
    hp_render_reset();
    for (int i = 0; i < 30; i++) hp_tick();
    hp_eq_int(hp_render_count(), 0, "thirty ticks inside one second cost nothing");
    next(2);
    hp_eq_int(renders_over(20, 5), 0, "the night face draws no seconds and is not redrawn for them");
    hp_eq_int(renders_over(60, 25), 1, "and once for the turn of the minute");
}

/* @req UI-96 */
static void e_paper_is_redrawn_once_a_minute(void)
{
    fresh();
    s_paper = true;
    fake_keep_seed("clock-faces", "face", "2");
    open_with_time();
    hp_eq_int(shown_int("page"), 0, "a kept night face is not opened on e-paper");
    hp_eq_int(renders_over(59, 0), 0, "e-paper shows no seconds");
    hp_eq_int(renders_over(2, 59), 1, "and moves with the minute");
    next(2);
    hp_eq_int(shown_int("page"), 0, "it has two faces: a dim one is no use on glass that gives no light");
    hp_eq_int(shown_int("faces"), 2, "and two dots");
}

int main(void)
{
    no_time_says_which_kind();
    the_figures_the_hands_and_the_date_are_one_instant();
    it_asks_for_the_time();
    a_tap_walks_the_faces_and_comes_back();
    every_face_can_show_no_time();
    the_choice_outlives_a_restart();
    a_kept_value_it_cannot_use_is_the_first_face();
    it_draws_only_when_something_moved();
    e_paper_is_redrawn_once_a_minute();
    return hp_done("clock-faces");
}
