/* What a drag's parts hold and report when the finger lifts or is taken away, that a `pressed` key never outlives its
 * press, and which actions a button's press delivers, and when. Numbers: 5 value units to a pixel on a 200 px track, a
 * step of 30. @req UI-57 @req UI-196 @req UI-197 */
#include <stdlib.h>

#include "lumilang_colors.h"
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

/* A control held to act: `pressed` alone, on a page the state can leave, with every on.drag* stated; `down` shows the flag. */
#define HELD \
    "{\"lumilang\":1,\"id\":\"held\",\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"col\",\"hidden\":\"{lv != 200}\",\"children\":[" \
    "{\"type\":\"box\",\"id\":\"track\",\"width\":200,\"height\":20,\"drag\":{\"pressed\":\"flag\"}" ALL_EVENTS "}]}," \
    "{\"type\":\"bar\",\"id\":\"level\",\"height\":\"6mm\",\"value\":{\"$\":\"lv\",\"min\":0,\"max\":1000}}," SHOWN "]}}"

static int32_t s_held_x, s_held_y;   /* where the control was pressed: a lift lands there even once it is gone */

/* The next sample of the finger, wherever it is. */
static void sample(bool down, int32_t x, int32_t y)
{
    rig_finger(x, y, down, rig_now() + 20);
    rig_run(rig_now());
}

static void press_held(void)
{
    boot_with(HELD);
    lumilang_dump_record_t row;
    check("setup: the held control is shown", rig_record("track", &row), "no control");
    s_held_x = row.area.x1 + 50;
    s_held_y = row.area.y1 + 5;
    sample(true, s_held_x, s_held_y);
}

static void flag_is(const char *what, int want)
{
    snprintf(got, sizeof got, "the flag reads %d, %d report(s); want %d and none", shown("down"), s_count, want);
    expect(what, shown("down") == want && s_count == 0);
}

static void held_to_act(void)
{
    press_held();
    rig_run(rig_now() + 2000);
    flag_is("a pressed-only key is 1 through a long still hold", 1);
    sample(false, s_held_x, s_held_y);
    flag_is("and the lift of that still finger puts it back", 0);

    press_held();
    sample(true, 400, 250);
    flag_is("it stays 1 while the finger has slid off the control", 1);
    sample(false, 400, 250);
    flag_is("and the lift out there puts it back", 0);

    press_held();
    rig_press_taken();
    sample(false, s_held_x, s_held_y);
    flag_is("the lift of a press the host took puts it back", 0);

    press_held();
    lumilang_report_t patched;
    lumilang_patch("{\"lv\":0}", &patched);
    rig_run(rig_now() + 20);
    flag_is("leaving the control's page puts it back at once, the finger still down", 0);
    sample(false, s_held_x, s_held_y);

    press_held();
    rig_load("{\"lumilang\":1,\"id\":\"next\",\"root\":{\"type\":\"col\",\"children\":[" SHOWN "]}}", "{}", &report);
    flag_is("another document starts without it, the finger still down", 0);
    sample(false, s_held_x, s_held_y);

    press_held();
    rig_screen_replace();   /* an update clearing the glass */
    rig_load(HELD, "{\"lv\":200}", &report);
    flag_is("a screen dropped and loaded again starts without it, the finger still down", 0);
    sample(false, s_held_x, s_held_y);

    press_held();
    uint32_t from = 0, to = 1;
    lumilang_retheme(&from, &to, 1);   /* a theme builds the screen again */
    rig_run(rig_now() + 40);
    flag_is("a theme's rebuild puts it back, the finger still down", 0);
    sample(false, s_held_x, s_held_y);
    flag_is("and the lift after that rebuild leaves it 0", 0);
}

/* A button's press (SPEC "A press, from touch-down to lift"): the controls of lumilang/examples/button-events, then the
 * presses that are taken away. `s_heard` lists each verb and the ms after touch-down it came at. */
static char s_heard[200];
static uint32_t s_landed;
static int32_t s_finger_x, s_finger_y;

static void hear(const char *verb)
{
    size_t length = strlen(s_heard);
    snprintf(s_heard + length, sizeof s_heard - length, "%s%s@%u", length ? " " : "", verb, (unsigned) (rig_now() - s_landed));
}

static void on_press_verb(const char *verb, const char *from) { (void) from; hear(verb); }
static void on_press_value(const char *verb, const char *from, double value) { (void) from; (void) value; hear(verb); }

static void boot_button(const char *doc, const char *state)
{
    world();
    rig_load(doc, state, &report);
    listen_events(on_press_verb, on_press_value);
}

/* The example's committed file `name`, found from this source's own place. */
static const char *example_file(const char *name, char *into, size_t room)
{
    char path[512];
    snprintf(path, sizeof path, "%.*s/../../lumilang/examples/button-events/%s", (int) (strrchr(__FILE__, '/') - __FILE__), __FILE__, name);
    FILE *file = fopen(path, "rb");
    size_t length = file ? fread(into, 1, room - 1, file) : 0;
    if (file) fclose(file);
    if (!length || length == room - 1) broke("%s is missing or longer than %zu bytes", path, room - 2);
    into[length] = '\0';
    return into;
}

static void boot_example(void)
{
    static char document[4096], state[256];
    boot_button(example_file("button-events.lumi.json", document, sizeof document),
                example_file("button-events.state.json", state, sizeof state));
}

static void finger_to(int32_t x, int32_t y)
{
    s_finger_x = x;
    s_finger_y = y;
    sample(true, x, y);
}

static lumilang_dump_record_t record_of(const char *id)
{
    lumilang_dump_record_t row = { 0 };
    if (!rig_record(id, &row)) broke("no record '%s' is shown", id);
    return row;
}

static void middle_of(const char *id, int32_t *x, int32_t *y)
{
    lumilang_dump_record_t row = record_of(id);
    *x = (row.area.x1 + row.area.x2) / 2;
    *y = (row.area.y1 + row.area.y2) / 2;
}

/* The finger lands on the middle of record `id`; `s_heard` starts over. */
static void land(const char *id)
{
    int32_t x, y;
    middle_of(id, &x, &y);
    s_heard[0] = '\0';
    s_landed = rig_now() + 20;
    finger_to(x, y);
}

/* The finger stays where it is, read every 20 ms, until `ms` after it landed. */
static void stay(uint32_t ms)
{
    while (rig_now() < s_landed + ms) sample(true, s_finger_x, s_finger_y);
}

static void lift(void) { sample(false, s_finger_x, s_finger_y); }

/* The finger drawn straight down by `pixels` in 8 px reads 16 ms apart, as a finger moves. */
static void drag_down(int32_t pixels)
{
    int32_t x = s_finger_x, y = s_finger_y;
    for (int32_t moved = 8; moved <= pixels; moved += 8) {
        finger_to(x, y + moved);
        stay((uint32_t) (2 * moved));
    }
}

static void heard_is(const char *what, const char *want)
{
    snprintf(got, sizeof got, "heard '%s'; want '%s'", s_heard, want);
    expect(what, !strcmp(s_heard, want));
}

static void reads(const char *what, const char *id, const char *want)
{
    snprintf(got, sizeof got, "'%s' reads '%s'; want '%s'", id, rig_text(id), want);
    expect(what, !strcmp(rig_text(id), want));
}

/* A pixel of record `id`'s fill, left of its caption. */
static uint16_t fill_of(const char *id)
{
    lumilang_dump_record_t row = record_of(id);
    return rig_pixel(row.area.x1 + 20, (row.area.y1 + row.area.y2) / 2);
}

static void a_tap_comes_at_the_lift(void)
{
    boot_example();
    uint16_t rest = fill_of("tap");
    land("tap");
    uint16_t down = fill_of("tap");
    stay(2000);
    heard_is("nothing is reported while a finger is down on a button with on.tap alone", "");
    lift();
    heard_is("its lift reports the tap, however long the finger stayed", "button.tap@2020");
    reads("and the example counts it", "tap", "Tap: 1");
    settle();   /* the button's own pressed look eases out */
    uint16_t after = fill_of("tap");
    snprintf(got, sizeof got, "the fill reads %04x at rest, %04x down, %04x after the lift", rest, down, after);
    expect("the button looks pressed from touch-down and not after the lift", down != rest && after == rest);
    int32_t x, y;
    middle_of("tap", &x, &y);
    land("tap");
    finger_to(470, y);   /* sideways: no scroll takes it */
    uint16_t off = fill_of("tap");
    snprintf(got, sizeof got, "the fill reads %04x with the finger slid off; want %04x", off, down);
    expect("a finger slid off the button leaves it looking pressed", off == down);
    lift();
    heard_is("and the lift off the button still taps", "button.tap@40");
    middle_of("tap", &x, &y);
    land("hold");
    finger_to(x + 200, y);   /* across more than down: the list scrolls down only, so no scroll takes it */
    stay(100);
    lift();
    heard_is("a finger slid across onto another button stays the first one's press", "button.short@120");
}

/* The list of buttons pulls: a drag down from a button at its top past the slop is the list's, never a press. @req UI-207 */
static void a_drag_down_from_a_button_pulls_the_list(void)
{
    boot_example();
    uint16_t rest = fill_of("tap");
    land("tap");
    drag_down(40);
    stay(500);   /* the pressed look eases out */
    uint16_t pulled = fill_of("tap");
    snprintf(got, sizeof got, "the fill reads %04x at rest, %04x pulled", rest, pulled);
    expect("a button the pull starts on stops looking pressed", pulled == rest);
    lift();
    heard_is("a short pull down from a button reports neither the button nor the pull", "");
    int32_t x, y;
    middle_of("hold", &x, &y);
    land("tap");
    drag_down(y - s_finger_y);
    lift();
    heard_is("a finger slid down onto another button presses neither", "");
    settle();
    land("tap");
    drag_down(240);
    lift();
    heard_is("a long pull down from a button reports the pull once and no tap", "button.pull@620 button.pull@620");
    reads("and the list counts it", "pulled", "Pulled: 1");
    land("tap");
    lift();
    heard_is("a tap without movement while it refreshes still taps", "button.tap@20");
}

static void a_hold_ends_the_press(void)
{
    boot_example();
    land("hold");
    stay(100);
    lift();
    heard_is("a short press on a button with on.hold taps", "button.short@120");
    land("hold");
    stay(380);
    heard_is("a hold has not come at 380 ms", "");
    stay(1500);
    heard_is("it comes once, at 400 ms, with the finger still down", "button.hold@400");
    lift();
    heard_is("and the lift after it reports nothing", "button.hold@400");
    reads("the example counts the short press and the hold apart", "hold", "Hold: 1, tap: 1");
    land("hold");
    finger_to(470, 310);
    stay(600);
    lift();
    heard_is("a hold still comes for a finger that slid off", "button.hold@400");
}

static void a_held_button_runs(void)
{
    boot_example();
    land("step");
    stay(440);
    lift();
    heard_is("a lift before the first step is a tap", "button.step@460");
    land("step");
    stay(900);
    heard_is("a run steps at 500 ms and every 200 ms after", "button.step@500 button.step@700 button.step@900");
    lift();
    heard_is("and its lift reports nothing", "button.step@500 button.step@700 button.step@900");
    reads("the example counts the tap and three steps", "step", "Step: 4");
    land("step");
    finger_to(470, 310);
    stay(700);
    lift();
    heard_is("a run goes on for a finger that slid off", "button.step@500 button.step@700");
}

static void the_talk_key_says_only_that_a_finger_is_there(void)
{
    boot_example();
    land("talk");
    reads("the example's talk key is 1 from touch-down", "talk_heard", "Talking");
    stay(1000);
    lift();
    reads("and 0 after the lift", "talk_heard", "Hold to talk");
    heard_is("nothing is reported for it", "");
}

#define PRESSED_DOC(root) "{\"lumilang\":1,\"id\":\"taken\",\"root\":{\"type\":\"col\",\"children\":[" root "]}}"
#define BUTTON(id, actions, extra) "{\"type\":\"button\",\"id\":\"" id "\",\"text\":\"" id "\",\"width\":200,\"height\":40" extra ",\"on\":{" actions "}}"
#define TAP_HOLD "\"tap\":\"b.tap\",\"hold\":\"b.hold\""
#define PAGED \
    PRESSED_DOC("{\"type\":\"col\",\"hidden\":\"{page != 0}\",\"children\":[" BUTTON("b", TAP_HOLD, ",\"disabled\":\"{off == 1}\"") "]}," \
                "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":[{\"type\":\"label\",\"text\":\"{n}\"}]}")

static void press_paged(void)
{
    boot_button(PAGED, "{\"page\":0,\"off\":0,\"n\":0}");
    land("b");
    stay(100);
}

/* The rest of a press held past the hold time, then lifted. */
static void heard_after(const char *what, const char *want)
{
    stay(700);
    lift();
    heard_is(what, want);
}

static void patched_while_down(const char *what, const char *patch, const char *want)
{
    press_paged();
    lumilang_report_t patched;
    lumilang_patch(patch, &patched);
    heard_after(what, want);
}

static void a_press_taken_away_delivers_nothing(void)
{
    patched_while_down("a state change that leaves the button keeps the press", "{\"n\":1}", "b.hold@400");
    patched_while_down("a page switch takes it", "{\"page\":1}", "");
    patched_while_down("disabling the button takes it", "{\"off\":1}", "");
    press_paged();
    rig_press_taken();
    heard_after("the host taking the press, as for an edge swipe, takes it", "");
    press_paged();
    rig_load(PRESSED_DOC(BUTTON("b", TAP_HOLD, "")), "{}", &report);
    heard_after("another document takes it", "");
    press_paged();
    uint32_t from = 0, to = 1;
    lumilang_retheme(&from, &to, 1);
    heard_after("a theme's rebuild takes it", "");
}

static void a_scroll_or_a_drag_takes_a_press_that_moves(void)
{
    boot_button("{\"lumilang\":1,\"id\":\"list\",\"root\":{\"type\":\"col\",\"scroll\":\"y\",\"height\":100,\"children\":["
                BUTTON("a", TAP_HOLD, "") "," BUTTON("b", TAP_HOLD, "") "," BUTTON("c", TAP_HOLD, "") "," BUTTON("d", TAP_HOLD, "") "]}}", "{}");
    uint16_t rest = fill_of("b");
    land("b");
    finger_to(s_finger_x, s_finger_y - 30);
    uint16_t scrolled = fill_of("b");
    snprintf(got, sizeof got, "the fill reads %04x after the scroll; want %04x, as at rest", scrolled, rest);
    expect("a press a scroll takes stops looking pressed", scrolled == rest);
    heard_after("and reports no tap and no hold", "");
    boot_button(PRESSED_DOC("{\"type\":\"box\",\"width\":300,\"height\":100,\"drag\":{\"x\":{\"set\":\"v\",\"min\":0,\"max\":100}},"
                            "\"children\":[" BUTTON("b", TAP_HOLD, "") "]}"), "{\"v\":0}");
    land("b");
    finger_to(s_finger_x + 40, s_finger_y);
    heard_after("a drag under the button takes a press that moves past its slop", "");
}

static void only_a_button_runs_and_epaper_runs_slower(void)
{
    boot_button(PRESSED_DOC("{\"type\":\"box\",\"id\":\"x\",\"width\":200,\"height\":40,\"on\":{\"tap\":\"x.tap\",\"repeat\":\"x.step\"}}"), "{}");
    land("x");
    stay(900);
    lift();
    heard_is("a box's on.repeat never runs: its lift just taps", "x.tap@920");
    boot_button(PRESSED_DOC(BUTTON("b", "\"hold\":\"b.hold\"", "")), "{}");
    land("b");
    stay(100);
    lift();
    heard_is("a short press on a button with on.hold alone reports nothing", "");
    lumilang_theme_cfg_t was = *lumilang_theme_cfg();
    lumilang_theme_set(was.direction, was.seed, was.mode, LUMILANG_DISPLAY_MONO, was.palette);
    boot_button(PRESSED_DOC(BUTTON("b", "\"tap\":\"b.tap\",\"repeat\":\"b.step\"", "")), "{}");
    land("b");
    stay(1300);
    lift();
    heard_is("an e-paper's run steps at 600 ms and every 600 ms", "b.step@600 b.step@1200");
    lumilang_theme_set(was.direction, was.seed, was.mode, was.display, was.palette);
}

RUN_ALL(kept, restored_and_cleared, taken_away, given_to_the_scroll, tapped, shapes_drag, held_to_act, a_tap_comes_at_the_lift, a_drag_down_from_a_button_pulls_the_list,
        a_hold_ends_the_press, a_held_button_runs, the_talk_key_says_only_that_a_finger_is_there, a_press_taken_away_delivers_nothing,
        a_scroll_or_a_drag_takes_a_press_that_moves, only_a_button_runs_and_epaper_runs_slower)
