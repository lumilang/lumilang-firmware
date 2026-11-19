/* UI-57: what a drag's parts hold and report when the finger lifts or is taken away. Release keeps the snapped value and
 * reports it at the point the finger lifted; restore and clear are the panel's alone; a tap below the slop sets an absolute
 * value where it landed; a cancel reports the value restored; a cross-axis first travel gives the press to the scroll.
 * Numbers come from SPEC "Drag": 5 value units to a pixel on a 200 px track, a step of 30. @req UI-57 */
#include <stdlib.h>

#include "lumilang_records_rig.h"

static char got[320];
static int s_count;
static struct { char verb[32]; double value; } s_log[16];
static lumilang_report_t report;
static uint32_t s_boot;

static void on_value(const char *verb, const char *from, double value)
{
    (void) from;
    if (s_count < 16) {
        snprintf(s_log[s_count].verb, sizeof s_log[0].verb, "%s", verb);
        s_log[s_count].value = value;
    }
    s_count++;
}

#define ALL_EVENTS ",\"on\":{\"drag\":\"track.move\",\"drag-end\":\"track.end\",\"drag-cancel\":\"track.cancel\"}"

/* The bars' keys as text, last so the tracks keep their place; sums, as a lone {lv} reads the snapped readout (UI-57). */
#define SHOWN \
    "{\"type\":\"label\",\"id\":\"level-text\",\"text\":\"{lv + 0}\"},{\"type\":\"label\",\"id\":\"down-text\",\"text\":\"{flag + 0}\"}," \
    "{\"type\":\"label\",\"id\":\"lone-text\",\"text\":\"{lv}\"}"

/* A 200 px track writing `lv` from 0 to 1000 in steps of 30; `extra` is more of the drag object; bars show `lv` and `down`. */
#define DOC(extra, part_extra, events) \
    "{\"lumilang\":1,\"id\":\"press\",\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"box\",\"id\":\"track\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000," \
    "\"step\":30" part_extra "}" extra "}" events "}," \
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"lv\",\"min\":0,\"max\":1000}}," \
    "{\"type\":\"bar\",\"id\":\"down\",\"height\":\"6mm\",\"value\":{\"$\":\"flag\",\"min\":0,\"max\":1}}," SHOWN "]}}"

/* `drag` on a shapes group's own node, as apply_drag() takes it on main; a size patch's drag stays unread: base behaviour, a
 * named difference from main. A 200 px group writing `lv`. */
#define SHAPES_DOC(drag) \
    "{\"lumilang\":1,\"id\":\"press\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"shapes\",\"id\":\"track\",\"width\":200,\"height\":20," \
    drag "}," "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"lv\",\"min\":0,\"max\":1000}}," SHOWN "]}}"
#define SHAPES_DRAG "\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000,\"step\":30}}"
#define SHAPES_SIZES(keys) "\"when\":{\"round\":{" keys "},\"compact\":{" keys "},\"regular\":{" keys "},\"wide\":{" keys "},\"portrait\":{" keys "},\"landscape\":{" keys "}}"

static const char *const KEEP = DOC(",\"pressed\":\"flag\"", "", ALL_EVENTS);
static const char *const RESTORE = DOC(",\"release\":\"restore\"", "", "");
static const char *const CLEAR = DOC(",\"release\":\"clear\"", "", "");
static const char *const RELATIVE = DOC(",\"mode\":\"relative\"", "", ALL_EVENTS);

/* Two tracks on the one key: `a` keeps what it writes, `b` releases as stated. */
#define PAIR(release) \
    "{\"lumilang\":1,\"id\":\"pair\",\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"box\",\"id\":\"a\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000,\"step\":30}}}," \
    "{\"type\":\"box\",\"id\":\"b\",\"width\":200,\"height\":20,\"drag\":{\"x\":{\"set\":\"lv\",\"min\":0,\"max\":1000,\"step\":30}," \
    "\"release\":\"" release "\"}}," \
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"lv\",\"min\":0,\"max\":1000}}," SHOWN "]}}"

/* The whole number a bar shows, read off its label; -1 when the label shows none. */
static int shown(const char *bar)
{
    char label[16], *end;
    snprintf(label, sizeof label, "%s-text", bar);
    const char *text = rig_text(label);
    long number = strtol(text, &end, 10);
    return end == text || *end ? -1 : (int) number;
}

static void boot_with(const char *doc)
{
    world();
    rig_load(doc, "{\"lv\":200}", &report);
    lumilang_dump_record_t row;
    check("setup: the document built", rig_record("level", &row), "no bar is shown");
    listen_events(NULL, on_value);
    s_count = 0;
    s_boot = rig_now();
}

static void finger(bool down, int32_t x, int32_t y, uint32_t ms)
{
    rig_finger_on("track", down, x, y, s_boot + ms);
}

/* Release sweeps run out. */
static void settle(void)
{
    rig_run(rig_now() + 1000);
}

static bool reported(int index, const char *verb, double value)
{
    return index < s_count && !strcmp(s_log[index].verb, verb) && s_log[index].value == value;
}

static void logged(void)
{
    int length = 0;
    got[0] = '\0';
    for (int index = 0; index < s_count && index < 16 && length < 260; index++)
        length += snprintf(got + length, sizeof got - (size_t) length, "%s=%g ", s_log[index].verb, s_log[index].value);
}

static void kept(void)
{
    boot_with(KEEP);
    finger(true, 50, 5, 1000);   /* 250 */
    snprintf(got, sizeof got, "the flag bar reads %d, the value bar %d", shown("down"), shown("level"));
    expect("pressed is 1 from touch-down", shown("down") == 1);
    finger(true, 100, 5, 1020);   /* 500, past the slop: the drag's, writing */
    snprintf(got, sizeof got, "the value bar reads %d; want 500: the live value is continuous", shown("level"));
    expect("while the finger moves the value is the finger's, not snapped", shown("level") == 500);
    snprintf(got, sizeof got, "the lone {lv} reads %d; want 510, the snapped readout", shown("lone"));
    expect("and a label of the lone key reads it snapped", shown("lone") == 510);
    logged();
    expect("on.drag reports the snapped value once the finger has moved", s_count == 1 && reported(0, "track.move", 510));
    finger(true, 110, 5, 1040);   /* 550 snaps to 540, 20 ms on */
    logged();
    expect("and not again within 250 ms", s_count == 1);
    finger(true, 120, 5, 1400);   /* 600 */
    logged();
    expect("and again after it, when the snapped value moved", s_count == 2 && reported(1, "track.move", 600));
    finger(true, 121, 5, 1700);   /* 605 still snaps to 600 */
    logged();
    expect("but not when the snapped value did not move", s_count == 2);
    finger(false, 104, 5, 1710);   /* the lift is at 520, which snaps to 510 */
    logged();
    expect("the lift reports once, the snapped value at the point the finger lifted", s_count == 3 && reported(2, "track.end", 510));
    settle();
    snprintf(got, sizeof got, "the value bar reads %d, the flag bar %d; want 510 and 0", shown("level"), shown("down"));
    expect("keep: the key holds the snapped value, and pressed is back to what it was", shown("level") == 510 && shown("down") == 0);
}

static void put_back(const char *what, const char *doc)
{
    boot_with(doc);
    finger(true, 50, 5, 1000);
    finger(true, 100, 5, 1020);
    int during = shown("level");
    finger(false, 100, 5, 1040);
    settle();
    snprintf(got, sizeof got, "%s: the value bar reads %d (during the drag %d), %d report(s); want 200 and none", what, shown("level"),
             during, s_count);
    expect(what, during == 500 && shown("level") == 200 && s_count == 0);
}

static void tapped(void)
{
    boot_with(KEEP);
    finger(true, 100, 5, 1000);
    finger(false, 101, 5, 1050);   /* 1 px: below the slop; 505 snaps to 510 */
    logged();
    expect("a tap on an absolute drag sets the value where it landed, and drag-end reports it",
           s_count == 1 && reported(0, "track.end", 510) && shown("level") == 510);
    boot_with(RELATIVE);
    finger(true, 100, 5, 1000);
    finger(false, 101, 5, 1050);
    snprintf(got, sizeof got, "the value bar reads %d, %d report(s); want 200 and none", shown("level"), s_count);
    expect("on a relative drag a tap moves nothing and reports nothing", shown("level") == 200 && s_count == 0);
}

/* LVGL sends a taken press its PRESS_LOST at the lift, not when it is taken: the reports are the same. */
static void taken_away(void)
{
    boot_with(KEEP);
    finger(true, 50, 5, 1000);
    finger(true, 100, 5, 1020);
    rig_press_taken();
    finger(false, 100, 5, 1040);
    logged();
    expect("a drag taken away reports on.drag-cancel with the value restored, once, and not a drag-end",
           s_count == 2 && reported(1, "track.cancel", 200));
    snprintf(got, sizeof got, "the value bar reads %d, the flag bar %d; want 200 and 0", shown("level"), shown("down"));
    expect("and puts the key and the flag back", shown("level") == 200 && shown("down") == 0);
}

static void given_to_the_scroll(void)
{
    boot_with(KEEP);
    finger(true, 100, 5, 1000);
    finger(true, 100, 40, 1020);   /* the first travel runs along y, the other axis */
    finger(true, 130, 40, 1040);
    finger(false, 130, 40, 1060);
    snprintf(got, sizeof got, "the value bar reads %d, %d report(s); want 200 and none", shown("level"), s_count);
    expect("a first travel across the axis gives the press to the scroll: no value moves, nothing is reported",
           shown("level") == 200 && s_count == 0);
}

static void drag_on(const char *id, int32_t from, int32_t to, uint32_t ms)
{
    rig_finger_on(id, true, from, 5, s_boot + ms);
    rig_finger_on(id, true, to, 5, s_boot + ms + 20);
    rig_finger_on(id, false, to, 5, s_boot + ms + 40);
    settle();
}

static void earlier_drag(const char *what, const char *release, int want)
{
    boot_with(release[0] == 'r' ? PAIR("restore") : PAIR("clear"));
    drag_on("a", 50, 100, 1000);   /* 500 snaps to 510, kept: an earlier drag's value */
    int earlier = shown("level");
    drag_on("b", 50, 150, 2000);
    snprintf(got, sizeof got, "%s: the value bar reads %d after the earlier drag's %d; want %d", what, shown("level"), earlier, want);
    expect(what, earlier == 510 && shown("level") == want);
}

static void restored_and_cleared(void)
{
    earlier_drag("restore puts back an earlier drag's value", "restore", 510);
    earlier_drag("clear leaves none, so the server's value shows", "clear", 200);
    put_back("restore puts back the value the press replaced and reports nothing", RESTORE);
    put_back("clear leaves none, so the server's value shows, and reports nothing", CLEAR);
}

static void shapes_drag(void)
{
    boot_with(SHAPES_DOC(SHAPES_DRAG));
    drag_on("track", 50, 100, 1000);   /* 500 snaps to 510 */
    snprintf(got, sizeof got, "a drag along a shapes group: the value bar reads %d; want 510", shown("level"));
    expect("a drag on a shapes group's node writes its key", shown("level") == 510);
    boot_with(SHAPES_DOC("\"hidden\":false"));
    drag_on("track", 50, 100, 1000);
    int32_t still = shown("level");
    boot_with(SHAPES_DOC(SHAPES_SIZES(SHAPES_DRAG)));
    drag_on("track", 50, 100, 1000);
    snprintf(got, sizeof got, "a drag along a shapes group whose size patch states it: the value bar reads %d; with no drag %d", shown("level"), (int) still);
    expect("a size patch's drag on a shapes group is not read: the same finger does what it does with none", shown("level") == still);
}

RUN_ALL(kept, restored_and_cleared, taken_away, given_to_the_scroll, tapped, shapes_drag)
