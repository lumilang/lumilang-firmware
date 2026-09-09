/*
 * A clock with six faces, and a tap moves to the next one.
 *
 * This replaces `clock-face` in the shipped set. `clock-face` stays in the
 * tree and stays in the store's `clock` demo set; what changed is which clock
 * a board on a wall runs. Everything `clock_face.c` did that a person could
 * see is done here - the parity list is research/neon-watchface.md section 4
 * and it is restated below, next to the code that carries each item, because
 * a swap that quietly drops a behaviour is a regression on every board rather
 * than a missing feature on a new one.
 *
 * The faces themselves are not this file's work. They were designed,
 * rendered, checked and costed in research/neon-watchface.md - F2 Halo, F1
 * Orbit and F3 Neon sweep, in that record's own numbering - and what is here
 * is the plugin that hosts them: one state document, one cadence, and the
 * switch. Three of the four need the arc style keys from UI-26 (#268); this
 * plugin does not reimplement any of them.
 *
 *
 * THE DOCUMENTS ARE COMMITTED MINIFIED, WHICH IS A COST DECISION
 * ---------------------------------------------------------------
 * Every other plugin's document in this tree is pretty-printed and these four
 * are not. Whitespace in a committed document is internal DRAM on every board
 * that renders it: `lumilangcheck` measures 6.6-7.2 bytes of retained DRAM per
 * byte of document text on these, and the biggest of them already retains
 * 11 KB - a fifth of what an esp32c3 has free. Read one with
 * `python3 -m json.tool < <face>.lumi.json`; there is deliberately no second,
 * readable copy in the tree, because two files that have to agree eventually
 * do not.
 *
 *
 * WHY FOUR DOCUMENTS AND NOT ONE WITH A `when`
 * --------------------------------------------
 * A `when` selects a class off the *device* - geometry, density, shape - and
 * a face is not a property of the device. There is no binding that selects a
 * style class off state either (SPEC.md section 5: a conditional `s` picks
 * between named classes, and every class it can pick still has to be in the
 * document). So a face is a document, four faces are four documents, and the
 * switch is view() answering with a different one. lumilang_render() compares
 * the document TEXT (lumilang.c, `doc_same`), so handing it another document is
 * a full rebuild with the old screen deleted first - which is the mechanism,
 * and which is measured rather than assumed; see the leak note below.
 *
 *
 * WHAT IS KEPT ACROSS A REBOOT: NOTHING, AND THAT IS THE DECISION
 * ---------------------------------------------------------------
 * The chosen face is RAM for the lifetime of a boot. It is never written, so
 * this plugin asks for no `keep` capability, spends nothing of the 24 KiB NVS
 * partition it would share with the Wi-Fi credentials, and puts no entry into
 * a flush budget an operator could drive in a loop.
 *
 * The argument for keeping it is that a person who chose Orbit gets Orbit
 * back. The argument against is three things at once, and they win:
 *
 *   - it is the wrong shape for the store. The plugin skill's first question
 *     is which of three stores a value belongs in, and a face is closest to
 *     "derived state" in the sense that matters: nothing is lost when it
 *     goes, and the panel is fully working without it. It is not a pairing
 *     token and it is not a zone somebody chose out of five;
 *   - the value changes on every tap, so unlike a setting that is chosen once
 *     it is a key somebody idly cycling would rewrite four times in four
 *     seconds. ESP-IDF's NVS does not write a value that has not changed, so
 *     the free case is the one where nothing happens; this is the other one;
 *   - a clock that comes back on a known face after a power cycle is
 *     defensible on its own terms. Face one is Halo, which is the face the
 *     design record recommends shipping.
 *
 * If this is ever revisited the change is small and local - a cap_keep_get()
 * in init() and a cap_keep_set() in event() - and it is deliberately left
 * that way rather than pre-built.
 *
 *
 * THE TAP, AND THE TWO GESTURES IT SHARES THE GLASS WITH
 * ------------------------------------------------------
 * The tap target is the ROOT COLUMN, full screen, and it is not the arc.
 * That is not incidental:
 *
 *   - an arc that carries an `on` stays LV_OBJ_FLAG_CLICKABLE
 *     (lumilang_build.inc: a bar or an arc has the flag removed only when it
 *     carries no action of its own), and a clickable LVGL arc is a DIAL - a
 *     finger on it drags its value. A face whose ring can be dragged to a
 *     different number of seconds is a face that lies about the time. Leaving
 *     the arcs actionless keeps the flag off them;
 *   - a tap that lands on an arc therefore falls through to the first
 *     clickable ancestor, which is the root column, so the whole glass is one
 *     target and there is exactly one.
 *
 * Against the system back gesture: nothing to arbitrate, and this is a
 * property of the recogniser rather than a hope. gesture.h states it - "a
 * gesture strip is a motion filter, not a touch surface... a press inside a
 * strip is not taken", and a stroke is claimed only after GEST_CLAIM_MM (4
 * mm) of inward travel inside GEST_CLAIM_MS (300 ms), "by which point it is
 * not a tap and could not have been meant as one". So a tap in the 4 mm edge
 * strip reaches this plugin like any other, and no node here carries
 * `gesture: "exclude"` - which would be the wrong tool anyway, since it is
 * for a control whose whole interaction is a drag.
 *
 * Against the recycler launcher's swipe (UI-23), whose recorded hazard is
 * that its axis IS the back gesture's: also nothing to arbitrate, for a
 * different reason. That hazard is about strokes. LVGL's own indev
 * arbitration is what separates this: a press that travels past the scroll
 * threshold scrolls the ancestor track and never delivers LV_EVENT_CLICKED,
 * and a press that does not travel delivers the click and never scrolls. The
 * threshold is lumilang's own 2 mm rather than LVGL's 10 (SPEC.md section 5), so
 * the boundary is tighter than the 4 mm the back gesture claims at - the
 * three thresholds order as 2 mm scroll < 4 mm gesture, and a tap is under
 * both. All three are exercised in the emulator rather than argued here.
 *
 *
 * THE PARITY LIST, ITEM BY ITEM
 * -----------------------------
 * 1. init() calls cap_time_sync(). Below, and for the same reason
 *    clock_face.c gives: it is what makes a board whose link is not Wi-Fi
 *    learn the time at all.
 * 2. plug_every(1000), armed once on the first tick.
 * 3. Two different sentences out of cap_time_state() for the two kinds of
 *    no-time, and the state is asked for rather than deduced. @req UI-25
 * 4. plug_refresh() only when the composed state moved. Kept, and it is
 *    honest to say that it suppresses nothing while a face sweeps: `ss`
 *    turns every second, so the string moves every second. It stays because
 *    it is what makes the face free again if a face without a sweep is ever
 *    added - Big Ben may well be one - and because a guard that is redundant
 *    today and correct tomorrow costs one strcmp.
 */
/* @req PLG-2 */
/* @req PLG-35 */
/* @req UI-24 */
/* @req UI-25 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cap_time.h"
#include "plug.h"

/* ------------------------------------------------------------- the faces
 *
 * One row per face, in the order a tap walks them. Adding a sixth is one
 * EMBED_TXTFILES entry in CMakeLists.txt, one extern, and one row here -
 * nothing else in this file knows how many there are, and the tap arithmetic
 * below is modulo the table rather than modulo a number written twice.
 *
 * Face one is Halo because it is the one the design record recommends
 * shipping, and because nothing persists the choice: face one is what a board
 * comes back on.
 *
 * Greenglow is the fourth, built the way #363's own investigation says
 * LVGL builds a clock: one `scale` node (UI-31, a thin wrap of LVGL's own
 * `lv_scale`) plus three flat needle siblings - real hour, minute and
 * second hands, not the arc-knob dot Classical was built with before any
 * of that existed.
 *
 * Recede is the fifth, built the other way the same investigation
 * considered: the `line` node (UI-29), a value-bound `needle` (UI-30) and a
 * `ticks` ring with a proximity nudge (UI-32) - a custom draw-primitive
 * composition rather than a widget wrap. Its second hand carries
 * `needle.nudge`: as it sweeps past a tick, that tick's own mark shifts
 * inward and back, recomputed fresh every frame from the ring's own stated
 * shape (lumilang_style.inc's `line_nudge_ticks()`) rather than a second
 * animation of its own.
 *
 * Greenglow and Recede are two answers to the same design question, kept
 * side by side on purpose rather than one replacing the other - see each
 * one's own requirement for which approach it demonstrates and why. Both
 * are distinct from Classical, not a replacement for it, the same way
 * `plugin/plugins/clock-faces/` already hosts more than one look at the
 * same idea (Halo/Orbit/Neonsweep all show the same digits three ways).
 *
 * Classical is the sixth and it is the odd one out: it draws NO digits.
 * Its hour and minute are two dots travelling round a four-marker dial - an
 * arc's knob was, at the time it was built, the only thing in LumiLang that
 * could be put at an arbitrary angle, so a "hand" was a dot - and its only
 * text is the UI-25 sentence. Left as it shipped rather than rebuilt on
 * `scale` or `needle`: a working, already-approved face gains nothing from
 * a rewrite nobody asked for. */
extern const char halo_start[]      asm("_binary_halo_lumi_json_start");
extern const char orbit_start[]     asm("_binary_orbit_lumi_json_start");
extern const char neonsweep_start[] asm("_binary_neonsweep_lumi_json_start");
extern const char greenglow_start[] asm("_binary_greenglow_lumi_json_start");
extern const char recede_start[]    asm("_binary_recede_lumi_json_start");
extern const char classical_start[] asm("_binary_classical_lumi_json_start");

typedef struct {
    const char *name;   /* what a log line and a test call it */
    const char *doc;    /* the embedded LumiLang document */
    /* Whether this face draws seconds.
     *
     * It is the only thing about a face this file knows, and it is here
     * because it is worth a factor of sixty. A face that sweeps has to be
     * redrawn on every one of the sixty ticks a minute; a face that does not
     * has to be redrawn once. The composed state is what decides that - the
     * guard below redraws when the string moves - so a face that draws no
     * seconds is given none, and its string then moves once a minute.
     *
     * Measured on the faces themselves: 15.3 M Ir/min with a sweep against
     * 0.44 M without. That is the difference between the most expensive face
     * here and the cheapest, and it is entirely this flag. */
    bool sweeps;
} face_t;

/* Greenglow and Recede both go before Classical, in either order relative
 * to each other, because the constraint that actually matters is what is
 * LAST: the tests land on FACE_COUNT-1 taps expecting the one face that
 * draws no seconds (test_clock_faces.c's own
 * a_face_with_no_seconds_is_not_redrawn_for_them()), and that is still
 * Classical - both new faces sweep, same as Halo/Orbit/Neonsweep.
 *
 * @req UI-31 - Greenglow's dial, built the way #363's own investigation
 * says LVGL itself builds a clock: one `scale` (61 ticks over a 60-wide
 * range, major every 5th - hour-and-5-minute marks in one pair) plus three
 * flat needle siblings. `h60` below is the one thing this face needs that
 * the others do not: an hour position already scaled into the same 0..60
 * range the scale's ticks and its minute/second needles share, since one
 * `lv_scale` has one range for everything drawn on it - unlike an arc's
 * knob, a needle's own binding cannot state a second range of its own
 * (SPEC.md's scale section says why).
 *
 * @req UI-29 @req UI-30 @req UI-32 - Recede's dial, the other answer to
 * the same investigation: a `ticks` ring composed from `line` and
 * `needle` nodes rather than a widget wrap - see clock_faces.c's own
 * `s_faces` entry and lumilang_style.inc for what it costs against
 * Greenglow's. */
static const face_t s_faces[] = {
    { "halo",      halo_start,      true  },
    { "orbit",     orbit_start,     true  },
    { "neonsweep", neonsweep_start, true  },
    { "greenglow", greenglow_start, true  },
    { "recede",    recede_start,    true  },
    { "classical", classical_start, false },
};

#define FACE_COUNT ((int) (sizeof s_faces / sizeof s_faces[0]))

/* The verb the documents emit. `sys.` is the runtime's everywhere and a
 * plugin document may not emit one (plug.h, test_boundaries.py); this is the
 * plugin's own. */
#define VERB_NEXT "face.next"

static int s_face;

/* The bound values, as a state document. Static because plug_refresh() does
 * not take ownership and the renderer reads it before returning.
 *
 * Eight keys and every face binds a subset: `note` is the sentence every face
 * carries, `time` is the digits four of the five draw, `lost` chooses lit or
 * dead and which of the hidden pair is shown, `ss` is the sweep, `hh_n`/`mm_n`
 * are Orbit's outer two rings, `h12m` is Classical's hour dot, and `h60` is
 * Greenglow's hour needle - h12m rescaled from 0..720 to the 0..60 range its
 * `scale` shares with its minute and second needles (@req UI-31). A face that
 * binds fewer costs nothing for the ones it ignores - lumilangcheck grades the
 * document's bindings against the state, not the other way round - which is
 * what lets one composition serve five documents. */
static char s_state[224];
static char s_drawn[sizeof s_state];

static bool s_armed;

static const char *view(void)
{
    return s_faces[s_face].doc;
}

static esp_err_t init(void)
{
    /* Parity item 1. Idempotent, and on a panel very nearly always a no-op
     * because the application asked at boot - but it is what makes this
     * plugin work in an image whose application did not, and on a board whose
     * link is not Wi-Fi. */
    cap_time_sync();
    s_face = 0;
    s_armed = false;
    s_drawn[0] = '\0';
    return ESP_OK;
}

/* Compose what every face binds.
 *
 * @req UI-24 - the time on the glass is the capability's answer. This
 * function keeps no clock, holds no timezone rule, and tests no year: it asks
 * cap_time_format() for digits and cap_time_state() for why there are none.
 *
 * @req UI-25 - and when there are none it says WHICH kind of none. `lost` is
 * the integer the documents switch on and `note` is the sentence a person
 * reads; both come from the same cap_time_state() answer, so the face and the
 * panel's own settings sheet cannot reach different conclusions about the
 * same board. */
static void build(void)
{
    /* "HH:MM:SS" in one call, so the digits on the glass and the three rings
     * around them are the same instant. Two calls could straddle a second and
     * draw a sweep that disagrees with the numerals it surrounds - and the
     * strftime is the capability's, in the panel's own zone, so this plugin
     * never reaches for localtime_r() and whatever TZ happened to be set. */
    char clock[16];
    char hhmm[8];
    const char *note = "";
    int lost = 0;
    int ss = 0, mi = 0, hh = 0, h12m = 0, h60 = 0;

    if (cap_time_format(clock, sizeof clock, "%H:%M:%S") >= 8) {
        hh = (clock[0] - '0') * 10 + (clock[1] - '0');
        mi = (clock[3] - '0') * 10 + (clock[4] - '0');
        ss = (clock[6] - '0') * 10 + (clock[7] - '0');
        memcpy(hhmm, clock, 5);
        hhmm[5] = '\0';
        /* Classical's hour dot, in minutes past twelve rather than in hours.
         * A dot that only moved on the hour would sit on the marker for an
         * hour and then jump, which is not what a dial does; 0..720 makes it
         * creep the way an hour hand creeps. */
        h12m = (hh % 12) * 60 + mi;
        /* Greenglow's own hour needle - @req UI-31. Same instant as h12m,
         * rescaled from minutes-past-twelve (0..720) down to the 0..60
         * range its scale's ticks and its other two needles share (one
         * lv_scale has one range for everything drawn on it - SPEC.md's
         * scale section). The division is genuinely lossy: h60 only
         * advances once every 12 real minutes, in one 6-degree step each
         * time, not continuously the way h12m itself does - a real
         * limitation of sharing one 60-position dial with the minute and
         * second needles, disclosed rather than papered over. */
        h60 = h12m / 12;
        /* And the seconds only where a face draws them. The state SHAPE does
         * not change - all eight keys are always written, so one composition
         * serves five documents and none of them has to know which face is
         * up - but a face that draws no seconds is handed a constant, and the
         * guard in tick() then finds the string unmoved fifty-nine times in
         * sixty. This is the line that makes Classical cost 0.44 M Ir/min
         * instead of 15.3 M. */
        if (!s_faces[s_face].sweeps) {
            ss = 0;
        }
    } else {
        snprintf(hhmm, sizeof hhmm, "--:--");
        /* Two states, two sentences, and the same two words clock_face.c
         * chose - a swap that reworded them would be a different screen for
         * the same board. */
        if (cap_time_state() == CAP_TIME_WAITING) {
            lost = 1;
            note = "no answer from the time server";
        } else {
            lost = 2;
            note = "no network yet";
        }
        /* Every ring at zero, and Classical's two dots hidden outright rather
         * than parked at twelve. A dead face whose rings still held the last
         * second they saw would be drawing a number it does not have; a dead
         * dial whose dots sat at zero would be drawing 12:00, which is worse,
         * because 12:00 is a time somebody could believe. That is the whole
         * of what UI-25 is protecting. */
    }

    snprintf(s_state, sizeof s_state,
             "{\"time\":\"%s\",\"note\":\"%s\",\"lost\":%d,"
             "\"ss\":%d,\"mm_n\":%d,\"hh_n\":%d,\"h12m\":%d,\"h60\":%d}",
             hhmm, note, lost, ss, mi, hh, h12m, h60);
}

/* Every second, not every LVGL pass. Parity item 2.
 *
 * A second is the resolution on the glass now rather than sixty times finer
 * than it needs to be: three of the four faces sweep a seconds ring, so the
 * tick that used to be spent to catch the turn of a minute early is the tick
 * that draws the sweep. What it still buys, unchanged, is that the note line
 * changes within a second of a sync landing. @req UI-24 */
static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(1000);
    }
    build();
    /* Parity item 4. */
    if (strcmp(s_state, s_drawn) != 0) {
        memcpy(s_drawn, s_state, sizeof s_drawn);
        plug_refresh(s_state);
    }
}

/* The tap.
 *
 * s_drawn is cleared rather than compared: the state has not moved - it is
 * the same second - but the DOCUMENT has, and plug_refresh() is the only way
 * to tell the runtime so. render() in main.c asks view() again on every
 * refresh, so the next document is what reaches lumilang_render(), which sees a
 * different text and rebuilds. The old screen is deleted before the new one
 * is built (lumilang.c, the `restorable` path), which is why cycling does not
 * accumulate - measured across a full cycle of every face and back rather
 * than read off that comment. */
static void event(const char *verb)
{
    if (!verb || strcmp(verb, VERB_NEXT) != 0) {
        return;
    }
    s_face = (s_face + 1) % FACE_COUNT;
    printf("@@FACE {\"face\":\"%s\",\"i\":%d,\"of\":%d}\n",
           s_faces[s_face].name, s_face, FACE_COUNT);
    fflush(stdout);
    build();
    memcpy(s_drawn, s_state, sizeof s_drawn);
    plug_refresh(s_state);
}

static void stop(void)
{
    s_armed = false;
    s_drawn[0] = '\0';
    /* s_face is deliberately NOT reset. Closing the app and opening it again
     * inside one boot is not a power cycle, and a face that reverted every
     * time somebody looked at the launcher would be a face nobody could
     * choose. init() is what returns it to face one, and init() runs at boot
     * and when a stopped plugin is started again. */
}

const plug_api_t clock_faces_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
