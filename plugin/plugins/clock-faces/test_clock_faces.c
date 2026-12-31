/* @req PLG-20
 * @req PLG-21
 * @req PLG-25
 * @req PLG-35
 * @req UI-24
 * @req UI-25
 *
 * What the clock composes and keeps, what a tap or a stroke does, and what it says with no time.
 *
 *     python3 plugin/host/harness.py test clock-faces
 *
 * The time capability is the real one over a scripted panel (plugin/host/fakes/fake_cap_time.c), so "it shows no time
 * because it was told there is none" is told apart from a host whose own clock is right. The minutes are asserted by
 * range: the zone here is the host's. */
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

static void the_figures_and_the_date_are_one_instant(void)
{
    fresh();
    open_with_time();
    int hm = shown_int("hm");
    hp_check(hm > 0 && hm < 1440, "the minutes since midnight are the figures and the light (%d)", hm);
    hp_check(shown_int("ss") >= 0 && shown_int("ss") < 60, "a second of the minute (%d)", shown_int("ss"));
    hp_eq_int(shown_int("lost"), 0, "the sentence is hidden");
    hp_eq_str(shown("mon"), "July", "the month");
    hp_eq_str(shown("short"), "Jul", "and its short form for a small glass");
    hp_eq_str(shown("day"), shown_int("d") == 1 ? "1" : "2", "the day in words is the day in figures");
    hp_check(!strcmp(shown("wd"), "Thu") || !strcmp(shown("wd"), "Fri"), "the weekday (%s)", shown("wd"));

    s_language = "de";
    beat();
    hp_check(!strcmp(shown("day"), "1.") || !strcmp(shown("day"), "2."), "the day with its point in German (%s)", shown("day"));
    fake_captime_answers(1614600000);   /* 1 March 2021 */
    beat();
    hp_eq_str(shown("mon"), "März", "an umlaut reaches the glass whole");
    hp_eq_str(shown("short"), "Mär", "and is not cut in half");
}

static void it_asks_for_the_time(void)
{
    fresh();
    fake_captime_waiting();
    hp_boot();
    hp_eq_int(fake_captime_sync_count(), 1, "init() calls cap_time_sync()");
}

/* --------------------------------------------------------------- the tap */

static bool shows(const char *id)
{
    char member[48];
    snprintf(member, sizeof member, "\"id\":\"clock_%s\"", id);
    return hp_doc() && strstr(hp_doc(), member);
}

static const char *const FACE[FACES] = { "landscape", "drums", "plaza" };

static void a_tap_or_a_stroke_walks_the_faces_and_comes_back(void)
{
    fresh();
    open_with_time();
    for (int page = 0; page < FACES; page++) {
        hp_check(shows(FACE[page]), "face %d is the %s", page, FACE[page]);
        hp_render_reset();
        next(1);
        hp_eq_int(hp_render_count(), 2, "a tap lets go of one design, then draws the next, though the second has not turned");
    }
    hp_check(shows(FACE[0]), "and the third tap is back at the first");
    hp_emit("face.last");
    hp_check(shows(FACE[2]), "a stroke the other way goes back");
    hp_render_reset();
    hp_emit("face.previous");
    hp_eq_int(hp_render_count(), 0, "a verb it does not own costs nothing");
}

extern const plug_api_t clock_faces_api;
extern void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);   /* host_plug.c */

/* A panel that has no room for the s_full-th render from now. */
static int s_rendered, s_full;
static bool s_opened_empty;
static void no_room(const plug_entry_t *app, const char *state_json)
{
    (void) state_json;
    const char *doc = app->api->view();
    if (!s_rendered) s_opened_empty = doc && strstr(doc, "clock_none");
    if (++s_rendered == s_full) plug_set_render_result(ESP_ERR_NO_MEM, "");
}

static void a_face_without_room_gives_way_to_the_first(void)
{
    fresh();
    open_with_time();
    s_rendered = 0;
    s_full = 2;
    hp_render_hook = no_room;
    next(1);
    hp_render_hook = NULL;
    hp_eq_int(s_rendered, 4, "the drums were tried, then the landscape, each after the empty screen");
    next(1);
    hp_check(shows("drums"), "and the next tap goes on from the landscape");
}

static void a_kept_face_without_room_gives_way_too(void)
{
    fresh();
    fake_keep_seed("clock-faces", "face", "2");
    s_rendered = 0;
    s_full = 2;
    hp_render_hook = no_room;
    open_with_time();
    hp_render_hook = NULL;
    hp_eq_int(s_rendered, 4, "it opens on the empty screen, tries the plaza once, then the landscape after the empty screen");
    hp_check(s_opened_empty, "the first render of an opening is the small one");
    next(1);
    hp_check(shows("drums"), "and a tap goes on from the landscape");
    clock_faces_api.stop();   /* left for home: init() does not run again */
    s_rendered = 0;
    hp_render_hook = no_room;
    plug_refresh(NULL);       /* opened again */
    clock_faces_api.tick();
    hp_render_hook = NULL;
    hp_check(s_opened_empty, "coming back opens on the empty screen too");
    hp_eq_int(s_rendered, 4, "and drums without room give way to the landscape");
}

static void a_tap_as_the_minute_turns_raises_the_plaza_at_once(void)
{
    fresh();
    fake_keep_seed("clock-faces", "face", "1");
    open_with_time();
    fake_captime_answers(AN_INSTANT + 60);
    next(1);
    hp_eq_str(shown("rise"), "0.12", "the tap met the turned minute first");
    hp_advance_ms(100);
    hp_tick();
    hp_check(strcmp(shown("rise"), "0.12") != 0, "and the figures go on rising without waiting a second");
}

static void every_face_can_show_no_time(void)
{
    fresh();
    fake_captime_waiting();
    open_and_tick();
    for (int page = 0; page < FACES; page++) {
        const char *doc = hp_doc();
        hp_check(doc && strstr(doc, "\"text\":\"{note}\""), "face %d draws the sentence", page);
        hp_check(doc && strstr(doc, "\"hidden\":\"{lost"), "face %d hides figures with no time behind them", page);
        hp_check(doc && strstr(doc, "\"emit\":\"face.next\"") && strstr(doc, "\"emit\":\"face.last\""), "face %d can be left", page);
        hp_check(doc && !strstr(doc, "\"up\":{"), "face %d leaves the stroke home to the panel", page);
        hp_check(doc && !strstr(doc, "pressed"), "face %d is not redrawn by a finger: a slow panel would miss the swipe to Settings or home", page);
        hp_eq_str(shown("note"), "no answer from the time server", "the sentence does not depend on the face");
        hp_eq_int(shown_int("hm"), 0, "nothing holds a time it does not have");
        next(1);
    }
}

static void a_face_is_read_once_while_it_stays_up(void)
{
    fresh();
    open_with_time();
    unsigned reads = hp_view_reads();   /* of bundles: the empty screen between two designs is text */
    for (int i = 0; i < 5; i++) beat();
    hp_eq_int((int) (hp_view_reads() - reads), 0, "a second patches the screen; it is not unpacked again");
    next(1);
    hp_eq_int((int) (hp_view_reads() - reads), 1, "another face is");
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
    hp_check(shows("drums"), "and is the one a restart comes back on");
}

static void a_kept_value_it_cannot_use_is_the_first_face(void)
{
    static const char *const BAD[] = { "", "3", "9", "x", "11", "-1" };
    for (unsigned i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        fresh();
        fake_keep_seed("clock-faces", "face", BAD[i]);
        open_with_time();
        hp_check(shows("landscape"), "anything but a face's number opens the first");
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
    hp_eq_int(renders_over(5, 0), 5, "the boat moves every second");
    hp_render_reset();
    for (int i = 0; i < 30; i++) hp_tick();
    hp_eq_int(hp_render_count(), 0, "thirty ticks inside one second cost nothing");
}

static void the_plazas_new_figures_rise(void)
{
    fresh();
    fake_keep_seed("clock-faces", "face", "2");
    open_with_time();
    hp_eq_str(shown("rise"), "1.00", "a face opens with its figures standing");
    fake_captime_answers(AN_INSTANT + 60);
    beat();
    hp_eq_str(shown("rise"), "0.12", "the minute turned: the new figures start in the paving");
    char last[8] = "0.12";
    for (int i = 0; i < 3; i++) {
        hp_advance_ms(100);
        hp_tick();
        hp_check(strcmp(shown("rise"), last) > 0, "and stand higher each step (%s)", shown("rise"));
        snprintf(last, sizeof last, "%s", shown("rise"));
    }
    hp_eq_str(last, "1.00", "up after a third of a second");
    hp_render_reset();
    hp_advance_ms(100);
    hp_tick();
    hp_eq_int(hp_render_count(), 0, "and the quick wakeup is over");
}

/* @req UI-96 */
static void e_paper_is_redrawn_once_a_minute(void)
{
    fresh();
    s_paper = true;
    fake_keep_seed("clock-faces", "face", "2");
    open_with_time();
    hp_check(shows("paper"), "e-paper has a face of its own, whatever was kept");
    hp_check(!strstr(hp_doc(), "\"ease\""), "and nothing on it eases");
    hp_eq_int(renders_over(59, 0), 0, "e-paper shows no seconds");
    hp_eq_int(renders_over(2, 59), 1, "and moves with the minute, in one step");
    next(1);
    hp_check(shows("paper"), "and there is no second one");
}

int main(void)
{
    no_time_says_which_kind();
    the_figures_and_the_date_are_one_instant();
    it_asks_for_the_time();
    a_tap_or_a_stroke_walks_the_faces_and_comes_back();
    a_face_without_room_gives_way_to_the_first();
    a_kept_face_without_room_gives_way_too();
    a_tap_as_the_minute_turns_raises_the_plaza_at_once();
    every_face_can_show_no_time();
    a_face_is_read_once_while_it_stays_up();
    the_choice_outlives_a_restart();
    a_kept_value_it_cannot_use_is_the_first_face();
    it_draws_only_when_something_moved();
    the_plazas_new_figures_rise();
    e_paper_is_redrawn_once_a_minute();
    return hp_done("clock-faces");
}
